#include "algo/thrp_engine/strategy/network/network_prepare.h"

#include <algorithm>
#include <bit>
#include <cmath>

#include "algo/zini_engine/base/click_plans.h"
#include "core/cancellation.h"
#include "core/compiler.h"
#include "core/datastructure/bit_mask.h"

namespace mss::thrp {

struct NetworkPrepare::Workspace {
    Neighbors neighbors;
    zini::ClickPlans::Frontier frontier;
    vector<long double> risk;
    vector<float> logSafe;
    Grid<unsigned char> reachable;
    vector<probability::ObservedBoard::Delta::Change> assumptions;
};

MSS_NOINLINE NetworkPrepare::Workspace &NetworkPrepare::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

void NetworkPrepare::Result::clear() {
    status = Status::Empty;
    input.rows = input.cols = input.mines = 0;
    input.moves.clear();
    input.boardFeatures.clear();
    input.candidateFeatures.clear();
}

void NetworkPrepare::prepare(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                             bool safeOnly, Result &result) {
    using Cell = probability::ObservedBoard::CellState;
    using Mark = probability::Basic::Mark;
    result.clear();
    NetworkType::Input &input = result.input;
    const Grid<Cell> &board = position.board.cells;
    const int rows = board.rows(), cols = board.cols(), n = rows * cols;
    input.rows = rows;
    input.cols = cols;
    input.mines = position.board.totalMines;

    Workspace &workspace = getWorkspace();
    vector<long double> &risk = workspace.risk;
    vector<float> &logSafe = workspace.logSafe;
    // 危险：为免重复填充，下面先写非 H 格，再由 frontierCells 补齐所有 H 格，之后才按格号读取。
    risk.resize(n);
    logSafe.resize(n);
    auto survival = [](long double p) { return (float)std::log(std::max(1e-12L, 1 - p)); };
    const long double outside = probability.boxes.tCellProbability;
    const float outsideLog = survival(outside), mineLog = survival(1);
    const Mark *marks = position.basic.marks[0];
    for (int i = 0; i < n; ++i) {
        if (marks[i] == Mark::H) continue;
        risk[i] = marks[i] == Mark::T ? outside : marks[i] == Mark::F;
        logSafe[i] = marks[i] == Mark::T ? outsideLog : marks[i] == Mark::F ? mineLog : 0.f;
    }
    // 同一组等概率格连续交付，整组只算一次对数。
    long double previous = outside;
    float previousLog = outsideLog;
    probability.boxes.frontierCells(positions.probabilities, position.structure, [&](int cell, long double p) {
        if (p != previous) {
            previous = p;
            previousLog = survival(p);
        }
        risk[cell] = p;
        logSafe[cell] = previousLog;
    });

    Neighbors &neighbors = workspace.neighbors;
    zini::ClickPlans::Frontier &frontier = workspace.frontier;
    neighbors.reset(rows, cols);
    zini::ClickPlans().build(neighbors, position.board, frontier);
    const DynamicBitset &hidden = frontier.hidden;
    Grid<unsigned char> &reachable = workspace.reachable;
    if (!safeOnly) {
        // 四角和距任意非零数字至多三步的格子可单开。逐行标出菱形覆盖范围。
        reachable.resize(rows, cols, 0);
        reachable[0][0] = reachable[0][cols - 1] = reachable[rows - 1][0] = reachable[rows - 1][cols - 1] = 1;
        for (int i = 0; i < n; ++i) {
            if (board[0][i] < Cell::Num1 || board[0][i] > Cell::Num8) continue;
            const int row = i / cols, col = i % cols;
            for (int y = std::max(0, row - 3); y <= std::min(rows - 1, row + 3); ++y) {
                const int r = 3 - std::abs(y - row);
                std::fill(reachable[y] + std::max(0, col - r), reachable[y] + std::min(cols, col + r + 1), 1);
            }
        }
    }

    vector<probability::ObservedBoard::Delta::Change> &assumptions = workspace.assumptions;
    zini::ClickPlans::Enumeration plans(neighbors, frontier, position.board, position.flags);
    zini::ClickPlans::Plan plan;
    // 同一双击中心的方案连续出现。首招前没有中心，格号用 -1 表示。
    int center = -1, mustOpen = 0, uncertain = 0;
    int peers[8] = {};
    bitMask<4> checked, possible;
    const bool complete = Cancellation::Check().dispatch([&]<bool cancellable>(Cancellation *task) {
        int scanned = 0;
        while (plans.next(plan)) {
            if constexpr (cancellable)
                if ((scanned++ & 63) == 0 && !task->running()) return false;
            const zini::Move &move = plan.move;
            const int cell = move.cell;
            if (move.kind == zini::Move::Kind::Open) {
                const bool safe = risk[cell] == 0;
                if (safeOnly ? safe : risk[cell] != 1 && reachable[0][cell])
                    input.moves.push_back({cell, 0, 0, 0, safe});
                continue;
            }
            if (board[0][cell] == Cell::Num0 ||
                (CountBits()(plan.opened) == 1 && !move.removeFlags && move.clicks(position) >= 2)) continue;
            const span<const int> near = neighbors.adjacent(cell);
            if (cell != center) {
                center = cell;
                mustOpen = uncertain = 0;
                checked = possible = {};
                for (int i = 0; i < near.size; ++i) {
                    const int x = near[i];
                    if (!hidden.test(x)) continue;
                    if (risk[x] == 0) mustOpen |= 1 << i;
                    else if (risk[x] != 1) uncertain |= 1 << i;
                }
            }
            const int opened = plan.opened & uncertain;
            if ((safeOnly && opened) || plan.opened != (mustOpen | opened)) continue;
            int flags = uncertain ^ opened;
            // 中心数字固定。雷或安全格中只剩一个位置待定时，单格概率已证明该选法存在。
            if ((flags & (flags - 1)) && (opened & (opened - 1))) {
                // 同一中心的未知邻格属于同一约束分量。同一 Box 内互换旗不影响任何数字。
                if (!checked.any()) {
                    const vector<probability::Structure::Result::CellLocation> &loc = position.structure.cellLoc;
                    for (int i = 0; i < near.size; ++i) {
                        if (!(uncertain & (1 << i))) continue;
                        peers[i] = 0;
                        for (int j = 0; j < near.size; ++j)
                            if ((uncertain & (1 << j)) && loc[near[i]].box == loc[near[j]].box) peers[i] |= 1 << j;
                    }
                }
                int key = 0;
                for (; flags; flags &= flags - 1) {
                    const int available = peers[std::countr_zero((unsigned)flags)] & ~key;
                    key |= available & -available;
                }
                if (!checked.test(key)) {
                    assumptions.clear();
                    for (int bits = key; bits; bits &= bits - 1) {
                        const int x = near[std::countr_zero((unsigned)bits)];
                        assumptions.push_back({x, board[0][x], Cell::ForcedMine});
                    }
                    if (Position().countWays(position, assumptions, positions) > 0) possible.set(key);
                    if constexpr (cancellable)
                        if (task->cancelled()) return false;
                    checked.set(key);
                }
                if (!possible.test(key)) continue;
            }
            input.moves.push_back({cell, move.addFlags, move.removeFlags, plan.opened, !opened});
        }
        return true;
    });
    if (!complete) {
        input.moves.clear();
        result.status = Result::Status::Cancelled;
        return;
    }

    const int total = input.moves.size;
    if (!total) return;
    if (total == 1) {
        result.status = Result::Status::Unique;
        return;
    }

    int unknown = input.mines;
    vector<float> &planes = input.boardFeatures;
    // 危险：前 16 个通道只改命中的格子，先清零。末四个通道随后整面覆盖，无需预清零。
    planes.resize(20 * n);
    std::fill_n(planes.data, 16 * n, 0.f);
    for (int i = 0; i < n; ++i) {
        const bool flag = position.flags.test(i);
        const int view = flag ? 10 : hidden.test(i) ? 9 : (int)board[0][i];
        planes[view * n + i] = 1;
        if (!hidden.test(i)) continue;
        if (marks[i] == Mark::H) planes[11 * n + i] = 1;
        else if (marks[i] != Mark::T)
            for (int x : neighbors.adjacent(i))
                if (!hidden.test(x)) {
                    planes[11 * n + i] = 1;
                    break;
                }
        planes[12 * n + i] = (float)risk[i];
        planes[13 * n + i] = !flag && risk[i] == 0;
        planes[14 * n + i] = risk[i] == 1;
        unknown -= risk[i] == 1;
        planes[15 * n + i] = logSafe[i];
    }
    const double safeCells = std::max(1, n - input.mines), mineCount = std::max(1, input.mines);
    std::fill_n(planes.data + 16 * n, n, (float)std::min(1., position.clicks() / safeCells));
    std::fill_n(planes.data + 17 * n, n, (float)(position.remainingSafe() / safeCells));
    std::fill_n(planes.data + 18 * n, n, (float)(unknown / mineCount));
    std::fill_n(planes.data + 19 * n, n, (float)(position.flags.popcount() / mineCount));
    // 危险：每招直接写满九项，避免先清零整张候选表。双击先初始化计数和概率再累加。
    input.candidateFeatures.resize(input.moves.size);
    for (int i = 0; i < input.moves.size; ++i) {
        const NetworkType::Candidate &candidate = input.moves[i];
        const bool chord = candidate.opened != 0;
        const zini::Move move(chord ? zini::Move::Kind::Chord : zini::Move::Kind::Open,
                              candidate.cell, candidate.addFlags, candidate.removeFlags);
        float *v = input.candidateFeatures[i];
        v[0] = chord;
        v[1] = move.clicks(position);
        v[3] = candidate.safe;
        if (!chord) {
            v[2] = 1;
            v[4] = (float)(1 - (double)risk[move.cell]);
            v[5] = v[6] = v[7] = v[8] = 0;
            continue;
        }
        v[2] = v[4] = v[5] = v[7] = v[8] = 0;
        v[6] = move.addFlags ? 1.f : 0.f;
        int bit = 1;
        for (int x : neighbors.adjacent(move.cell)) {
            const float p = planes[12 * n + x];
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
    result.status = Result::Status::Ready;
}

} // 命名空间 mss::thrp
