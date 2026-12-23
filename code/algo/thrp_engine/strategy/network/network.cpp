#include "algo/thrp_engine/strategy/network/network.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <type_traits>

#include "algo/thrp_engine/base/click_plans.h"
#include "core/assert.h"
#include "core/compiler.h"
#include "core/datastructure/bit_mask.h"

namespace mss::thrp {

struct Network::Workspace {
    Topology topology;
    ClickPlans::Frontier frontier;
    vector<long double> risk, moveRisk;
    vector<probability::ObservedBoard::Delta::Change> assumptions;
    vector<float> maps, scratch;
    int mapRows, mapCols;

    Workspace() : mapRows(0), mapCols(0) {}
};

MSS_NOINLINE Network::Workspace &Network::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

Network::Model::Model(int rows, int cols) : rows_(rows), cols_(cols) { assert_(rows > 0 && cols > 0, "网络尺寸必须为正"); }
int Network::Model::rows() const { return rows_; }
int Network::Model::cols() const { return cols_; }
bool Network::Model::supports(int rows, int cols) const {
    return rows == rows_ && (cols == cols_ || (rows == 16 && cols_ == 16 && cols == 30));
}
bool Network::Model::hasWeights() const { return weights_.size != 0; }

bool Network::Model::loadWeights(span<const float> weights) {
    if (weights.size != 357314) return false;
    for (float value : weights)
        if (!std::isfinite(value)) return false;
    weights_.resize(weights.size);
    std::copy_n(weights.data, weights.size, weights_.data);
    return true;
}

void Network::Decision::swap(Decision &other) {
    std::swap(rows, other.rows);
    std::swap(cols, other.cols);
    moves.swap(other.moves);
    boardFeatures.swap(other.boardFeatures);
    candidateFeatures.swap(other.candidateFeatures);
}

int Network::prepare(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                     const Config &config, Move &unique, Decision &decision, const Move *played) {
    using Cell = probability::ObservedBoard::CellState;
    using Mark = probability::Basic::Mark;
    decision.moves.clear();
    decision.boardFeatures.clear();
    decision.candidateFeatures.resize(0, 0, 0.f);
    const Grid<Cell> &board = position.board.cells;
    const int rows = board.rows(), cols = board.cols();
    assert_(rows == config.rows && cols == config.cols, "网络规格与盘面不符");
    decision.rows = rows;
    decision.cols = cols;
    Workspace &workspace = getWorkspace();
    Topology &topology = workspace.topology;
    topology.reset(rows, cols);
    ClickPlans::Frontier &frontier = workspace.frontier;
    ClickPlans().build(topology, position.board, frontier);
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
    const bool expert = rows == 16 && cols == 30;
    vector<long double> &moveRisk = workspace.moveRisk;
    moveRisk.clear();
    bool hasSafe = false;
    ClickPlans::Enumeration plans(topology, frontier, position.board, position.flags);
    ClickPlans::Plan plan;
    while (plans.next(plan)) {
        const Move &move = plan.move;
        const int cell = move.cell;
        bool safe = true;
        assumptions.clear();
        if (move.kind == Move::Kind::Open) {
            if (risk[cell] == 1 || !reachable(cell)) continue;
            safe = risk[cell] == 0;
        } else {
            if (board[0][cell] == Cell::Num0 ||
                (CountBits()(plan.opened) == 1 && move.clicks(position) >= 2 && !move.removeFlags))
                continue;
            // 中心数字固定，目标旗全部为雷就能保证其余未揭邻格安全。
            bool possible = true;
            int bit = 1;
            for (int x : topology.adjacent(cell)) {
                if (plan.opened & bit) {
                    if (risk[x] == 1) {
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
        long double ways = 0;
        if (assumptions.size >= 2) {
            ways = Position().countWays(position, assumptions, positions);
            if (!(ways > 0)) continue;
        }
        if (expert) {
            // 双击存活等价于目标旗全部为雷。多面未确定旗复用上面的相容布局数。
            long double loss = 0;
            if (move.kind == Move::Kind::Open) loss = risk[cell];
            else if (assumptions.size == 1) loss = 1 - risk[assumptions[0].cell];
            else if (assumptions.size > 1) loss = 1 - ways / probability.totalWays;
            moveRisk.push_back(loss);
            hasSafe |= safe;
        }
        decision.moves.push_back({move, safe, plan.opened});
    }
    const int count = decision.moves.size;
    if (count < 2) {
        if (count) unique = decision.moves[0].move;
        decision.moves.clear();
        return count;
    }
    if (expert) {
        const long double limit = hasSafe ? 0.1L : *std::min_element(moveRisk.data, moveRisk.data + count);
        int kept = 0;
        for (int i = 0; i < count; ++i)
            if (moveRisk[i] <= limit + 1e-12L || (played && decision.moves[i].move == *played))
                decision.moves[kept++] = decision.moves[i];
        decision.moves.resize(kept);
    }
    features(position, decision);
    return count;
}

void Network::features(const Position::State &position, Decision &decision) {
    Workspace &workspace = getWorkspace();
    const Topology &topology = workspace.topology;
    const ClickPlans::Frontier &frontier = workspace.frontier;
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
    std::fill_n(planes.data + 16 * n, n, (float)(position.clicks() / safeCells));
    std::fill_n(planes.data + 17 * n, n, (float)(position.remainingSafe() / safeCells));
    std::fill_n(planes.data + 18 * n, n, (float)(unknown / mineCount));
    std::fill_n(planes.data + 19 * n, n, (float)(position.flags.popcount() / mineCount));
    decision.candidateFeatures.resize(decision.moves.size, 9, 0.f);
    for (int i = 0; i < decision.moves.size; ++i) {
        const Decision::Candidate &candidate = decision.moves[i];
        const Move &move = candidate.move;
        float *v = decision.candidateFeatures[i];
        v[0] = move.kind == Move::Kind::Chord;
        v[1] = (float)move.clicks(position);
        v[3] = candidate.safe;
        if (move.kind == Move::Kind::Open) {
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

void Network::infer(const Model &model, const Decision &decision, vector<float> &scores) {
    const int rows = decision.rows, cols = decision.cols, n = rows * cols, stride = cols + 2;
    assert_(model.supports(rows, cols) && model.hasWeights() && decision.boardFeatures.size == 20 * n &&
                decision.candidateFeatures.rows() == (int)decision.moves.size && decision.candidateFeatures.cols() == 9,
            "网络输入或权重不完整");
    Workspace &workspace = getWorkspace();
    Topology &topology = workspace.topology;
    topology.reset(rows, cols);
    // 输入和残差块的中间结果复用同一张图。每张图外围保留一圈零。
    const mss::size_t size = (mss::size_t)(rows + 2) * stride * 64;
    vector<float> &maps = workspace.maps;
    int &mapRows = workspace.mapRows, &mapCols = workspace.mapCols;
    if (mapRows != rows || mapCols != cols) {
        mapRows = rows;
        mapCols = cols;
        maps.resize(3 * size);
        std::fill_n(maps.data, maps.size, 0.f);
    }
    vector<float> &scratch = workspace.scratch;
    scratch.resize(128 + 64 + 456);
    float *global = scratch.data, *mid = global + 128, *fields = mid + 64;
    float *temp = maps.data, *h = temp + size, *next = h + size;
    const float *cursor = model.weights_.data;
    auto at = [&](int cell) { return (stride + 1 + cell + 2 * (cell / cols)) * 64; };
    auto silu = [](float x) { return x / (1.f + std::exp(-x)); };
    for (int i = 0; i < n; ++i)
        for (int c = 0; c < 20; ++c)
            temp[at(i) + c] = decision.boardFeatures[c * n + i];

    auto conv = [&](const float *src, float *dst, int channels, bool activate) {
        const float *bias = cursor + 9 * channels * 64;
        for (int y = 0; y < rows; ++y) {
            // 八个相邻输出共用一行权重，行尾逐格收完。
            auto tile = [&]<int width>(int x, std::integral_constant<int, width>) {
                float *out = dst + ((y + 1) * stride + x + 1) * 64;
                for (int start = 0; start < 64; start += 4) {
                    // 危险：只读写由偏置初始化的输出行。
                    float sums[width][4];
                    for (int i = 0; i < width; ++i)
                        std::copy_n(bias + start, 4, sums[i]);
                    const float *w = cursor + start;
                    for (int dy = 0; dy < 3; ++dy)
                        for (int dx = 0; dx < 3; ++dx) {
                            const float *base = src + ((y + dy) * stride + x + dx) * 64;
                            for (int c = 0; c < channels; ++c, w += 64) {
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC unroll 8
#endif
                                for (int i = 0; i < width; ++i) {
                                    const float v = base[i * 64 + c];
                                    for (int j = 0; j < 4; ++j)
                                        sums[i][j] += v * w[j];
                                }
                            }
                        }
                    for (int i = 0; i < width; ++i)
                        std::copy_n(sums[i], 4, out + 64 * i + start);
                }
                if (activate)
                    for (int j = 0; j < width * 64; ++j)
                        out[j] = silu(out[j]);
            };
            int x = 0;
            for (; x + 8 <= cols; x += 8)
                tile(x, std::integral_constant<int, 8>{});
            for (; x < cols; ++x)
                tile(x, std::integral_constant<int, 1>{});
        }
        cursor = bias + 64;
    };
    auto pool = [&]() {
        std::fill_n(global, 64, 0.f);
        std::copy_n(h + at(0), 64, global + 64);
        for (int i = 0; i < n; ++i) {
            const float *p = h + at(i);
            for (int j = 0; j < 64; ++j) {
                global[j] += p[j];
                global[64 + j] = std::max(global[64 + j], p[j]);
            }
        }
        for (int j = 0; j < 64; ++j)
            global[j] /= n;
    };
    auto dense = [&](const float *w, const float *input, int count) {
        std::copy_n(w + count * 64, 64, mid);
        for (int i = 0; i < count; ++i)
            for (int j = 0; j < 64; ++j)
                mid[j] += input[i] * w[i * 64 + j];
    };
    conv(temp, h, 20, true);
    for (int block = 0; block < 4; ++block) {
        if (block == 2) {
            pool();
            dense(cursor, global, 128);
            cursor += 129 * 64;
            for (int i = 0; i < n; ++i)
                for (int j = 0; j < 64; ++j)
                    h[at(i) + j] += mid[j];
        }
        conv(h, temp, 64, true);
        conv(temp, next, 64, false);
        for (int i = 0; i < n; ++i) {
            int p = at(i);
            for (int j = 0; j < 64; ++j)
                h[p + j] = silu(h[p + j] + next[p + j]);
        }
    }
    pool();
    std::copy_n(global, 128, fields + 64);
    const float *chord = cursor + 198 * 64 + 65;
    scores.resize(decision.moves.size);
    for (int i = 0; i < decision.moves.size; ++i) {
        const Decision::Candidate &candidate = decision.moves[i];
        const Move &move = candidate.move;
        const float *values = decision.candidateFeatures[i];
        std::copy_n(h + at(move.cell), 64, fields);
        const bool isChord = move.kind == Move::Kind::Chord;
        if (isChord) {
            auto neighbors = [&](int mask, float *sum) {
                float *maximum = sum + 64;
                std::fill_n(sum, 64, 0.f);
                std::fill_n(maximum, 64, mask ? -std::numeric_limits<float>::infinity() : 0.f);
                int bit = 1;
                for (int x : topology.adjacent(move.cell)) {
                    if (mask & bit) {
                        const float *p = h + at(x);
                        for (int j = 0; j < 64; ++j) {
                            sum[j] += p[j];
                            maximum[j] = std::max(maximum[j], p[j]);
                        }
                    }
                    bit <<= 1;
                }
            };
            neighbors(move.addFlags, fields + 192);
            neighbors(candidate.opened, fields + 320);
            std::copy_n(values, 4, fields + 448);
            std::copy_n(values + 5, 4, fields + 452);
        } else
            std::copy_n(values, 5, fields + 192);
        const int count = isChord ? 456 : 197;
        const float *head = isChord ? chord : cursor;
        dense(head, fields, count);
        const float *last = head + (count + 1) * 64;
        float value = last[64];
        for (int j = 0; j < 64; ++j)
            value += silu(mid[j]) * last[j];
        scores[i] = value;
    }
}

int Network::best(const Decision &decision, span<const float> scores) {
    assert_(decision.moves.size > 0 && scores.size == (int)decision.moves.size, "评分与候选数量不符");
    int index = 0;
    for (int i = 1; i < scores.size; ++i)
        if (scores[i] > scores[index] || (scores[i] == scores[index] && decision.moves[i].move < decision.moves[index].move))
            index = i;
    return index;
}

Move Network::finish(const Decision &decision, span<const float> scores) { return decision.moves[best(decision, scores)].move; }

Move Network::finish(const Decision &decision, span<const float> scores, Result &result) {
    result.recommended = best(decision, scores);
    result.moves.resize(scores.size);
    for (int i = 0; i < scores.size; ++i)
        result.moves[i] = {decision.moves[i].move, scores[i], decision.moves[i].safe};
    return result.moves[result.recommended].move;
}

} // namespace mss::thrp
