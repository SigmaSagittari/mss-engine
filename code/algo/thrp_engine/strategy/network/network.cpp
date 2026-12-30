#include "algo/thrp_engine/strategy/network/network.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <type_traits>

#include "algo/zini_engine/base/click_plans.h"
#include "core/assert.h"
#include "core/cancellation.h"
#include "core/compiler.h"
#include "core/datastructure/bit_mask.h"

namespace mss::thrp {

struct Network::Workspace {
    zini::Topology topology;
    zini::ClickPlans::Frontier frontier;
    vector<long double> risk;
    vector<probability::ObservedBoard::Delta::Change> assumptions;
    vector<float> maps, scratch;
    int mapRows, mapCols, mapWidth;

    Workspace() : mapRows(0), mapCols(0), mapWidth(0) {}
};

MSS_NOINLINE Network::Workspace &Network::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

Network::Model::Model(int rows, int cols)
    : rows_(rows), cols_(cols), width_(0), blocks_(0), policySize_(0), knots_(0), expSlope_(false), boost_(0) { assert_(rows > 0 && cols > 0, "网络尺寸必须为正"); }
int Network::Model::rows() const { return rows_; }
int Network::Model::cols() const { return cols_; }
bool Network::supports(int rows, int cols, int mines) const {
    return rows > 0 && rows <= 100 && cols > 0 && cols <= 100 && mines >= 0 && mines < rows * cols &&
           !(rows == 9 && cols == 9 && mines == 10);
}
bool Network::Model::hasWeights() const { return weights_.size != 0; }

bool Network::Model::loadWeights(span<const float> weights) {
    if (rows_ != 16 || cols_ != 16 || weights.size != 357314) return false;
    for (float value : weights)
        if (!std::isfinite(value)) return false;
    width_ = 64;
    blocks_ = 2;
    knots_ = 0;
    weights_.resize(weights.size);
    std::copy_n(weights.data, weights.size, weights_.data);
    return true;
}

bool Network::Model::conditional() const { return knots_ != 0; }

bool Network::Model::loadBundle(span<const unsigned char> bytes) {
    // 小端版本 03：规格、标志、两段长度、校准点数、效率偏置，随后是两张 FP32 表和 FP16 权重。
    if (bytes.size < 36 || std::memcmp(bytes.data, "MSSNN03", 8)) return false;
    auto word = [&](int offset) {
        const unsigned char *p = bytes.data + offset;
        return (unsigned)p[0] | (unsigned)p[1] << 8 | (unsigned)p[2] << 16 | (unsigned)p[3] << 24;
    };
    const unsigned w = word(8), blocks = word(12), flags = word(16), knots = word(28);
    if (!((w == 96 && blocks == 4) || (w == 64 && blocks == 2)) || (flags != 1 && flags != 2) || knots < 2 || knots > 65535) return false;
    // 输入卷积、前后两组残差块、上下文、两个动作头及三组条件参数。
    const int policy = 181*w + 4*blocks*(9*w + 1)*w + (2*w + 1)*w + (10*w + 17)*w + 2 + 18*w;
    const int helper = 49602;
    const int tableSize = 2*((int)knots + 17), start = 36 + 4*tableSize;
    const int count = policy + helper;
    if (word(20) != (unsigned)policy || word(24) != helper || bytes.size != start + 2*count) return false;
    const float boost = std::bit_cast<float>(word(32));
    if (!std::isfinite(boost) || boost < 0 || boost > 1) return false;
    auto entry = [&](int i) { return std::bit_cast<float>(word(36 + 4*i)); };
    for (int i = 0; i < tableSize; i += 2) {
        const float x = entry(i), y = entry(i + 1);
        if (!std::isfinite(x) || !std::isfinite(y) || x <= 0 || y <= 0 ||
            (i && i != 2*(int)knots && x <= entry(i - 2))) return false;
    }
    if (entry(0) != 0.15f || entry(2*(int)knots - 2) != 1.20f) return false;
    for (int i = start + 1; i < bytes.size; i += 2)
        if ((bytes[i] & 0x7c) == 0x7c) return false;

    width_ = w;
    blocks_ = blocks;
    policySize_ = policy;
    knots_ = knots;
    expSlope_ = flags == 2;
    boost_ = boost;
    tables_.resize(tableSize);
    for (int i = 0; i < tableSize; ++i) tables_[i] = entry(i);
    weights_.resize(count);
    for (int i = 0; i < count; ++i) {
        const unsigned char *p = bytes.data + start + 2*i;
        const unsigned h = p[0] | p[1] << 8, mag = h & 0x7fff;
        // 非规格化数是 2^-24 的整数倍，规格化数直接调整指数偏置。
        const float v = mag < 1024 ? mag * 0x1p-24f : std::bit_cast<float>((mag << 13) + (112u << 23));
        weights_[i] = h & 0x8000 ? -v : v;
    }
    return true;
}

float Network::Model::scoreScale(float lambda) const {
    assert_(conditional() && lambda >= 0.15f && lambda <= 1.20f, "斜率未落在模型校准范围内");
    int hi = 2;
    while (hi + 2 < 2*knots_ && lambda > tables_[hi]) hi += 2;
    const float t = (lambda - tables_[hi - 2]) / (tables_[hi] - tables_[hi - 2]);
    return tables_[hi - 1] + t * (tables_[hi + 1] - tables_[hi - 1]);
}

void Network::Decision::swap(Decision &other) {
    std::swap(rows, other.rows);
    std::swap(cols, other.cols);
    std::swap(mines, other.mines);
    std::swap(manualLambda, other.manualLambda);
    moves.swap(other.moves);
    boardFeatures.swap(other.boardFeatures);
    candidateFeatures.swap(other.candidateFeatures);
}

int Network::prepare(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                     const Config &config, zini::Move &unique, Decision &decision) {
    using Cell = probability::ObservedBoard::CellState;
    using Mark = probability::Basic::Mark;
    decision.moves.clear();
    decision.boardFeatures.clear();
    decision.candidateFeatures.resize(0, 0, 0.f);
    const Grid<Cell> &board = position.board.cells;
    const int rows = board.rows(), cols = board.cols();
    if (!supports(rows, cols, position.board.totalMines)) return 0;
    assert_(rows == config.rows && cols == config.cols, "网络规格与盘面不符");
    decision.rows = rows;
    decision.cols = cols;
    decision.mines = position.board.totalMines;
    const bool safeOnly = decision.safeOnly();
    // 高级固定 18%，自定义盘取模型斜率下限。
    decision.manualLambda = decision.intermediate() ? config.manualLambda : decision.expert() ? (float)-std::log(0.82) : 0.15f;
    Workspace &workspace = getWorkspace();
    zini::Topology &topology = workspace.topology;
    topology.reset(rows, cols);
    zini::ClickPlans::Frontier &frontier = workspace.frontier;
    zini::ClickPlans().build(topology, position.board, frontier);
    vector<long double> &risk = workspace.risk;
    risk.resize(topology.cellCount());
    for (int i = 0; i < topology.cellCount(); ++i) {
        Mark mark = position.basic.marks[0][i];
        long double p = 0;
        if (mark == Mark::F)
            p = 1;
        else if (mark == Mark::T)
            p = probability.boxes.tCellProbability;
        else if (mark == Mark::H)
            p = probability::Probability().mineProbability(probability.boxes, positions.probabilities, i, position.basic,
                                                           position.structure);
        risk[i] = p;
    }
    auto reachable = [&](int cell) {
        const int r = cell / cols, c = cell % cols;
        if ((!r || r == rows - 1) && (!c || c == cols - 1)) return true;
        for (int y = std::max(0, r - 3); y <= std::min(rows - 1, r + 3); ++y) {
            const int radius = 3 - std::abs(y - r);
            for (int x = std::max(0, c - radius); x <= std::min(cols - 1, c + radius); ++x)
                if (board[y][x] >= Cell::Num1 && board[y][x] <= Cell::Num8) return true;
        }
        return false;
    };
    vector<probability::ObservedBoard::Delta::Change> &assumptions = workspace.assumptions;
    zini::ClickPlans::Enumeration plans(topology, frontier, position.board, position.flags);
    zini::ClickPlans::Plan plan;
    while (plans.next(plan)) {
        const zini::Move &move = plan.move;
        const int cell = move.cell;
        bool safe = true;
        assumptions.clear();
        if (move.kind == zini::Move::Kind::Open) {
            safe = risk[cell] == 0;
            if (safeOnly ? !safe : risk[cell] == 1 || !reachable(cell)) continue;
        } else {
            if (board[0][cell] == Cell::Num0 ||
                (CountBits()(plan.opened) == 1 && move.clicks(position) >= 2 && !move.removeFlags))
                continue;
            // 中心数字固定，目标旗全部为雷就能保证其余未揭邻格安全。
            bool possible = true;
            int bit = 1;
            for (int x : topology.adjacent(cell)) {
                if (plan.opened & bit) {
                    if (risk[x] == 1 || (safeOnly && risk[x] != 0)) {
                        possible = false;
                        break;
                    }
                    if (risk[x] != 0) safe = false;
                } else if (frontier.hidden.test(x)) {
                    if (!risk[x]) {
                        possible = false;
                        break;
                    }
                    if (risk[x] != 1) assumptions.push_back({x, board[0][x], Cell::ForcedMine});
                }
                bit <<= 1;
            }
            if (!possible) continue;
        }
        if (assumptions.size >= 2 && !(Position().countWays(position, assumptions, positions) > 0)) continue;
        decision.moves.push_back({move, safe, plan.opened});
    }
    const int count = decision.moves.size;
    if (count < 2) {
        if (count) unique = decision.moves[0].move;
        decision.moves.clear();
        return count;
    }
    features(position, decision);
    return count;
}

void Network::features(const Position::State &position, Decision &decision) {
    Workspace &workspace = getWorkspace();
    const zini::Topology &topology = workspace.topology;
    const zini::ClickPlans::Frontier &frontier = workspace.frontier;
    const DynamicBitset &hidden = frontier.hidden;
    const vector<long double> &risk = workspace.risk;
    const int n = topology.cellCount(), mines = position.board.totalMines;
    int unknown = mines;
    vector<float> &planes = decision.boardFeatures;
    planes.resize(20 * n);
    std::fill_n(planes.data, 16 * n, 0.f);
    for (int i = 0; i < n; ++i) {
        const bool flag = position.flags.test(i);
        const int view = flag ? 10 : hidden.test(i) ? 9 : (int)position.board.cells[0][i];
        planes[view * n + i] = 1;
        if (!hidden.test(i)) continue;
        for (int x : topology.adjacent(i))
            if (!hidden.test(x)) {
                planes[11 * n + i] = 1;
                break;
            }
        planes[12 * n + i] = (float)risk[i];
        planes[13 * n + i] = !flag && risk[i] == 0;
        planes[14 * n + i] = risk[i] == 1;
        unknown -= risk[i] == 1;
        planes[15 * n + i] = (float)std::log(std::max(1e-12L, 1 - risk[i]));
    }
    const double safeCells = std::max(1, n - mines), mineCount = std::max(1, mines);
    std::fill_n(planes.data + 16 * n, n, (float)std::min(1., position.clicks() / safeCells));
    std::fill_n(planes.data + 17 * n, n, (float)(position.remainingSafe() / safeCells));
    std::fill_n(planes.data + 18 * n, n, (float)(unknown / mineCount));
    std::fill_n(planes.data + 19 * n, n, (float)(position.flags.popcount() / mineCount));
    decision.candidateFeatures.resize(decision.moves.size, 9, 0.f);
    for (int i = 0; i < decision.moves.size; ++i) {
        const Decision::Candidate &candidate = decision.moves[i];
        const zini::Move &move = candidate.move;
        float *v = decision.candidateFeatures[i];
        v[0] = move.kind == zini::Move::Kind::Chord;
        v[1] = (float)move.clicks(position);
        v[3] = candidate.safe;
        if (move.kind == zini::Move::Kind::Open) {
            v[2] = 1;
            v[4] = (float)(1 - (double)risk[move.cell]);
            continue;
        }
        v[6] = move.addFlags ? 1.f : 0.f;
        int bit = 1;
        for (int x : topology.adjacent(move.cell)) {
            float p = planes[12 * n + x];
            if (move.addFlags & bit) {
                v[5] += p;
                v[6] = std::min(v[6], p);
            }
            if (candidate.opened & bit) {
                ++v[2];
                v[7] += p;
                v[8] = std::max(v[8], p);
            }
            bit <<= 1;
        }
    }
}

float Network::infer(const Model &model, const Decision &decision, vector<float> &scores) {
    const int rows = decision.rows, cols = decision.cols, n = rows * cols, stride = cols + 2;
    assert_(supports(rows, cols, decision.mines) && model.hasWeights() && decision.boardFeatures.size == 20 * n &&
                decision.candidateFeatures.rows() == (int)decision.moves.size && decision.candidateFeatures.cols() == 9,
            "网络输入或权重不完整");
    Workspace &workspace = getWorkspace();
    zini::Topology &topology = workspace.topology;
    topology.reset(rows, cols);
    vector<float> &maps = workspace.maps, &scratch = workspace.scratch;
    float lambda = 0;
    auto forward = [&]<int W, bool cancellable>(const float *cursor, int blocks, Cancellation *task) {
        const int size = (rows + 2) * stride * W;
        maps.resize(3 * size);
        // 三张图顺序复用。切换宽度时只清空边界，内部由各层完全覆盖。
        if (workspace.mapRows != rows || workspace.mapCols != cols || workspace.mapWidth != W) {
            workspace.mapRows = rows;
            workspace.mapCols = cols;
            workspace.mapWidth = W;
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
        scratch.resize(2*W + 4 + 96 + 7*W + 8 + 6*W);
        float *global = scratch.data, *mid = global + 2*W + 4, *fields = mid + 96;
        float *temp = maps.data, *h = temp + size, *next = h + size;
        auto at = [&](int cell) { return (stride + 1 + cell + 2 * (cell / cols)) * W; };
        auto silu = [](float x) { return x / (1.f + std::exp(-x)); };
        for (int i = 0; i < n; ++i)
            for (int c = 0; c < 20; ++c)
                temp[at(i) + c] = decision.boardFeatures[c * n + i];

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
        auto dense = [&](const float *w, const float *input, int count, int outputs, float *out) {
            std::copy_n(w + count * outputs, outputs, out);
            for (int i = 0; i < count; ++i)
                for (int j = 0; j < outputs; ++j)
                    out[j] += input[i] * w[i * outputs + j];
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
            for (int i = 0; i < 4; ++i) global[64 + i] = decision.boardFeatures[(16 + i) * n];
            dense(cursor, global, 68, 96, mid);
            for (int j = 0; j < 96; ++j) mid[j] = silu(mid[j]);
            dense(cursor + 69*96, mid, 96, 2, fields);
            const float bv = std::max(1.f, 80 + 12*fields[0]), rem = std::max(1.f, 30 + 16*fields[1]);
            const float eff = bv / (std::round(global[64] * (n - decision.mines)) + rem);
            const vector<float> &table = model.tables_;
            int i = 2*model.knots_;
            if (model.expSlope_) {
                lambda = std::clamp(model.boost_ + table[i + 1] * (eff * eff) / bv, 0.15f, 1.20f);
            } else {
                while (i + 2 < (int)table.size && eff + model.boost_ > table[i]) i += 2;
                lambda = std::clamp(table[i + 1] * (eff * eff) / bv, 0.15f, 1.20f);
            }
            return true;
        } else {
            // 三组 FiLM 向量按盘面共享，顺序为全局上下文、单开和双击。每组先偏移再缩放。
            float *film = fields + 7*W + 8;
            if (lambda) {
                const float x = (lambda - 0.675f) / 0.525f;
                const float code[] = {x, 1.5f*x*x - 0.5f, x*(2.5f*x*x - 1.5f)};
                const float *w = model.weights_.data + model.policySize_ - 18*W;
                for (int i = 0; i < 6*W; i += 2*W)
                    for (int j = 0; j < 2*W; ++j) {
                        const float *p = w + 3*i + j;
                        film[i + j] = code[0]*p[0] + code[1]*p[2*W] + code[2]*p[4*W];
                    }
            }
            dense(cursor, global, 2*W, W, mid);
            cursor += (2*W + 1)*W;
            for (int i = 0; i < n; ++i)
                for (int j = 0; j < W; ++j) {
                    float &v = h[at(i) + j];
                    v += mid[j];
                    if (lambda) v = v * (1 + film[W + j]) + film[j];
                }
            for (int i = 0; i < blocks; ++i)
                if (!residual()) return false;
            pool();
            std::copy_n(global, 2*W, fields + W);
            const float *chord = cursor + (3*W + 6)*W + W + 1;
            scores.resize(decision.moves.size);
            for (int i = 0; i < decision.moves.size; ++i) {
                const Decision::Candidate &candidate = decision.moves[i];
                const zini::Move &move = candidate.move;
                const float *values = decision.candidateFeatures[i];
                std::copy_n(h + at(move.cell), W, fields);
                const bool isChord = move.kind == zini::Move::Kind::Chord;
                if (isChord) {
                    auto neighbors = [&](int mask, float *sum) {
                        float *maximum = sum + W;
                        std::fill_n(sum, W, 0.f);
                        std::fill_n(maximum, W, mask ? -std::numeric_limits<float>::infinity() : 0.f);
                        int bit = 1;
                        for (int x : topology.adjacent(move.cell)) {
                            if (mask & bit) {
                                const float *p = h + at(x);
                                for (int j = 0; j < W; ++j) {
                                    sum[j] += p[j];
                                    maximum[j] = std::max(maximum[j], p[j]);
                                }
                            }
                            bit <<= 1;
                        }
                    };
                    neighbors(move.addFlags, fields + 3*W);
                    neighbors(candidate.opened, fields + 5*W);
                    std::copy_n(values, 4, fields + 7*W);
                    std::copy_n(values + 5, 4, fields + 7*W + 4);
                } else
                    std::copy_n(values, 5, fields + 3*W);
                const int count = isChord ? 7*W + 8 : 3*W + 5;
                const float *head = isChord ? chord : cursor;
                dense(head, fields, count, W, mid);
                const float *last = head + (count + 1)*W;
                if (lambda) {
                    const float *params = film + (isChord ? 4 : 2)*W;
                    for (int j = 0; j < W; ++j) mid[j] = mid[j] * (1 + params[W + j]) + params[j];
                }
                float value = last[W];
                for (int j = 0; j < W; ++j) value += silu(mid[j]) * last[j];
                scores[i] = value;
            }
            return true;
        }
    };
    const bool complete = Cancellation::Check().dispatch([&]<bool cancellable>(Cancellation *task) {
        const float *weights = model.weights_.data;
        if (model.conditional()) {
            lambda = decision.manualLambda;
            if (!lambda && !forward.template operator()<32, cancellable>(weights + model.policySize_, 2, task)) return false;
        }
        if (model.width_ == 64) return forward.template operator()<64, cancellable>(weights, model.blocks_, task);
        return forward.template operator()<96, cancellable>(weights, model.blocks_, task);
    });
    if (!complete) {
        scores.clear();
        return 0;
    }
    if (lambda > 0) {
        const float scale = model.scoreScale(lambda);
        for (int i = 0; i < scores.size; ++i) scores[i] /= scale;
    }
    return lambda;
}

int Network::best(const Decision &decision, span<const float> scores) {
    assert_(decision.moves.size > 0 && scores.size == (int)decision.moves.size, "评分与候选数量不符");
    int index = 0;
    for (int i = 1; i < scores.size; ++i)
        if (scores[i] > scores[index] || (scores[i] == scores[index] && decision.moves[i].move < decision.moves[index].move))
            index = i;
    return index;
}

zini::Move Network::finish(const Decision &decision, span<const float> scores) { return decision.moves[best(decision, scores)].move; }

zini::Move Network::finish(const Decision &decision, span<const float> scores, Result &result) {
    result.lambda = 0;
    result.recommended = best(decision, scores);
    result.moves.resize(scores.size);
    for (int i = 0; i < scores.size; ++i)
        result.moves[i] = {decision.moves[i].move, scores[i], decision.moves[i].safe};
    return result.moves[result.recommended].move;
}

} // namespace mss::thrp
