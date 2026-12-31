#include "algo/thrp_engine/strategy/network/network_cpu.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <type_traits>

#include "core/algorithm/neighbors.h"
#include "core/assert.h"
#include "core/cancellation.h"
#include "core/compiler.h"

namespace mss::thrp {

struct NetworkCpu::Workspace {
    vector<float> maps, scratch;
    int rows, cols, width;

    Workspace() : rows(0), cols(0), width(0) {}
};

MSS_NOINLINE NetworkCpu::Workspace &NetworkCpu::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

float NetworkCpu::silu(float x) { return x / (1.f + std::exp(-x)); }

void NetworkCpu::dense(const float *w, const float *input, int count, int outputs, float *out) {
    std::copy_n(w + count * outputs, outputs, out);
    for (int i = 0; i < count; ++i)
        for (int j = 0; j < outputs; ++j)
            out[j] += input[i] * w[i * outputs + j];
}

void NetworkCpu::infer(const NetworkType::Model &loaded, const NetworkType::Input &input, float lambda, NetworkType::Prediction &result) {
    const NetworkType::Model::Weights &model = loaded.parameters();
    const vector<float> &board = input.boardFeatures;
    const int rows = input.rows, cols = input.cols, mines = input.mines;
    const int n = rows * cols, stride = cols + 2;
    assert_(loaded.hasWeights() && board.size == 20 * n && input.candidateFeatures.size == input.moves.size, "网络输入或权重不完整");
    Workspace &workspace = getWorkspace();
    vector<float> &maps = workspace.maps, &scratch = workspace.scratch;
    vector<float> &scores = result.scores;
    scores.clear();
    auto run = [&]<int W, bool cancellable>(const float *cursor, int blocks, Cancellation *task) {
        const int size = (rows + 2) * stride * W;
        // 危险：为省去整图清零，规格变化时只填零边界。首层只读下面写入的 20 个通道，
        // 后续卷积覆盖全部内部通道。scratch 的各段由池化、全连接及候选特征拼接首次写入。
        if (workspace.rows != rows || workspace.cols != cols || workspace.width != W) {
            maps.clear();
            maps.resize(3 * size);
            scratch.clear();
            scratch.resize(2*W + 4 + 96 + 7*W + 8 + 6*W);
            workspace.rows = rows;
            workspace.cols = cols;
            workspace.width = W;
            for (int k = 0; k < 3; ++k) {
                float *base = maps.data + k * size;
                std::fill_n(base, stride * W, 0.f);
                std::fill_n(base + size - stride * W, stride * W, 0.f);
                for (int y = 1; y <= rows; ++y) {
                    std::fill_n(base + y * stride * W, W, 0.f);
                    std::fill_n(base + (y * stride + cols + 1) * W, W, 0.f);
                }
            }
        }
        float *global = scratch.data, *mid = global + 2*W + 4, *fields = mid + 96;
        float *temp = maps.data, *h = temp + size, *next = h + size;
        auto at = [&](int cell) { return (stride + 1 + cell + 2 * (cell / cols)) * W; };
        for (int i = 0; i < n; ++i)
            for (int c = 0; c < 20; ++c)
                temp[at(i) + c] = board[c * n + i];

        auto conv = [&](const float *src, float *dst, int channels, bool activate) {
            const float *bias = cursor + 9 * channels * W;
            for (int y = 0; y < rows; ++y) {
                if constexpr (cancellable)
                    if (!task->running()) return false;
                // 八个相邻输出共用一行权重，行尾逐格收完。
                auto tile = [&]<int tileSize>(int x, std::integral_constant<int, tileSize>) {
                    float *out = dst + ((y + 1) * stride + x + 1) * W;
                    for (int start = 0; start < W; start += 4) {
                        // 危险：只读写由偏置初始化的输出行。
                        float sums[tileSize][4];
                        for (int i = 0; i < tileSize; ++i)
                            std::copy_n(bias + start, 4, sums[i]);
                        const float *w = cursor + start;
                        for (int dy = 0; dy < 3; ++dy)
                            for (int dx = 0; dx < 3; ++dx) {
                                const float *base = src + ((y + dy) * stride + x + dx) * W;
                                for (int c = 0; c < channels; ++c, w += W) {
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC unroll 8
#endif
                                    for (int i = 0; i < tileSize; ++i) {
                                        const float v = base[i * W + c];
                                        for (int j = 0; j < 4; ++j)
                                            sums[i][j] += v * w[j];
                                    }
                                }
                            }
                        for (int i = 0; i < tileSize; ++i)
                            std::copy_n(sums[i], 4, out + W * i + start);
                    }
                    if (activate)
                        for (int j = 0; j < tileSize * W; ++j)
                            out[j] = silu(out[j]);
                };
                int x = 0;
                for (; x + 8 <= cols; x += 8)
                    tile(x, std::integral_constant<int, 8>{});
                for (; x < cols; ++x)
                    tile(x, std::integral_constant<int, 1>{});
            }
            cursor = bias + W;
            return true;
        };
        auto pool = [&]() {
            std::fill_n(global, W, 0.f);
            std::copy_n(h + at(0), W, global + W);
            for (int i = 0; i < n; ++i) {
                const float *p = h + at(i);
                for (int j = 0; j < W; ++j) {
                    global[j] += p[j];
                    global[W + j] = std::max(global[W + j], p[j]);
                }
            }
            for (int j = 0; j < W; ++j)
                global[j] /= n;
        };
        auto residual = [&]() {
            if (!conv(h, temp, W, true) || !conv(temp, next, W, false)) return false;
            for (int i = 0; i < n; ++i) {
                int p = at(i);
                for (int j = 0; j < W; ++j)
                    h[p + j] = silu(h[p + j] + next[p + j]);
            }
            return true;
        };
        if (!conv(temp, h, 20, true)) return false;
        for (int i = 0; i < blocks; ++i)
            if (!residual()) return false;
        pool();
        if constexpr (W == 32) {
            for (int i = 0; i < 4; ++i) global[64 + i] = board[(16 + i) * n];
            dense(cursor, global, 68, 96, mid);
            for (int j = 0; j < 96; ++j) mid[j] = silu(mid[j]);
            dense(cursor + 69*96, mid, 96, 2, fields);
            const float bv = std::max(1.f, 80 + 12*fields[0]), rem = std::max(1.f, 30 + 16*fields[1]);
            const float eff = bv / (std::round(global[64] * (n - mines)) + rem);
            const vector<float> &table = model.tables;
            int i = 2*model.knots;
            if (model.expSlope) {
                lambda = std::clamp(model.boost + table[i + 1] * (eff * eff) / bv, 0.15f, 1.20f);
            } else {
                while (i + 2 < table.size && eff + model.boost > table[i]) i += 2;
                lambda = std::clamp(table[i + 1] * (eff * eff) / bv, 0.15f, 1.20f);
            }
            return true;
        } else {
            // 三组 FiLM 向量按盘面共享，顺序为全局上下文、单开和双击。每组先偏移再缩放。
            float *film = fields + 7*W + 8;
            const float x = (lambda - 0.675f) / 0.525f;
            const float code[] = {x, 1.5f*x*x - 0.5f, x*(2.5f*x*x - 1.5f)};
            const float *w = model.weights.data + model.policySize - 18*W;
            for (int i = 0; i < 6*W; i += 2*W)
                for (int j = 0; j < 2*W; ++j) {
                    const float *p = w + 3*i + j;
                    film[i + j] = code[0]*p[0] + code[1]*p[2*W] + code[2]*p[4*W];
                }
            dense(cursor, global, 2*W, W, mid);
            cursor += (2*W + 1)*W;
            for (int i = 0; i < n; ++i)
                for (int j = 0; j < W; ++j) {
                    float &v = h[at(i) + j];
                    v += mid[j];
                    v = v * (1 + film[W + j]) + film[j];
                }
            for (int i = 0; i < blocks; ++i)
                if (!residual()) return false;
            pool();
            std::copy_n(global, 2*W, fields + W);
            const float scale = model.scoreScale(lambda);
            scores.resize(input.moves.size);
            for (int i = 0; i < input.moves.size; ++i) {
                if constexpr (cancellable)
                    if (i % 32 == 0 && !task->running()) return false;
                const NetworkType::Candidate &candidate = input.moves[i];
                const int cell = candidate.cell;
                const float *values = input.candidateFeatures[i];
                const int row = cell / cols, col = cell % cols;
                std::copy_n(h + at(cell), W, fields);
                const bool isChord = candidate.opened != 0;
                const float *head = cursor;
                if (isChord) {
                    auto neighbors = [&](int mask, float *sum) {
                        float *maximum = sum + W;
                        std::fill_n(sum, W, 0.f);
                        std::fill_n(maximum, W, mask ? -std::numeric_limits<float>::infinity() : 0.f);
                        int bit = 1;
                        forEachAdjacent(row, col, rows, cols, [&](int y, int x) {
                            if (mask & bit) {
                                const float *p = h + ((y + 1) * stride + x + 1) * W;
                                for (int j = 0; j < W; ++j) {
                                    sum[j] += p[j];
                                    maximum[j] = std::max(maximum[j], p[j]);
                                }
                            }
                            bit <<= 1;
                        });
                    };
                    neighbors(candidate.addFlags, fields + 3*W);
                    neighbors(candidate.opened, fields + 5*W);
                    std::copy_n(values, 4, fields + 7*W);
                    std::copy_n(values + 5, 4, fields + 7*W + 4);
                    head += (3*W + 6)*W + W + 1;
                } else
                    std::copy_n(values, 5, fields + 3*W);
                const int count = isChord ? 7*W + 8 : 3*W + 5;
                dense(head, fields, count, W, mid);
                const float *last = head + (count + 1)*W;
                const float *params = film + (isChord ? 4 : 2)*W;
                for (int j = 0; j < W; ++j) mid[j] = mid[j] * (1 + params[W + j]) + params[j];
                float value = last[W];
                for (int j = 0; j < W; ++j) value += silu(mid[j]) * last[j];
                scores[i] = value / scale;
            }
            return true;
        }
    };
    const bool complete = Cancellation::Check().dispatch([&]<bool cancellable>(Cancellation *task) {
        const float *weights = model.weights.data;
        if (!lambda && !run.template operator()<32, cancellable>(weights + model.policySize, 2, task)) return false;
        if (model.width == 64) return run.template operator()<64, cancellable>(weights, model.blocks, task);
        return run.template operator()<96, cancellable>(weights, model.blocks, task);
    });
    result.cancelled = !complete;
    if (!complete) scores.clear();
    result.lambda = complete ? lambda : 0;
}

} // 命名空间 mss::thrp
