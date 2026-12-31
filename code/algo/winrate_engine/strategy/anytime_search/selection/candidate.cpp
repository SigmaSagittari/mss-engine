#include "algo/winrate_engine/strategy/anytime_search/selection/candidate.h"

#include <algorithm>
#include <cmath>

#include "core/algorithm/neighbors.h"
#include "core/compiler.h"

namespace mss::winrate {

struct Candidate::Workspace {
    vector<int> component, sizes, pending;
    vector<probability::ObservedBoard::CellId> needed;
    Grid<long double> coarse;
};

MSS_NOINLINE Candidate::Workspace &Candidate::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

bool Candidate::offEdgeCandidate(const probability::ObservedBoard::Result &board, probability::ObservedBoard::CellId cell) {
    const auto [row, col] = board.pos(cell);
    const int rows = board.cells.rows(), cols = board.cells.cols();
    int adjacent = 0;
    forEachAdjacent(row, col, rows, cols, [&](int r, int c) {
        adjacent += board.cells[r][c] == probability::ObservedBoard::CellState::Hidden;
    });
    if (adjacent == 2 || adjacent == 3) return true;

    const int offsets[4][2] = {{2, 0}, {-2, 0}, {0, 2}, {0, -2}};
    for (const int (&offset)[2] : offsets) {
        const int r = row + offset[0], c = col + offset[1];
        if (r >= 0 && r < rows && c >= 0 && c < cols && probability::ObservedBoard().isNumber(board.cells[r][c])) return true;
    }
    return false;
}

bool Candidate::isDead(const probability::Observe::Result &observation) {
    int digits = 0;
    for (int digit = 0; digit <= 8; ++digit)
        if (observation.probability[digit] != 0.0L && ++digits == 2) return false;
    return digits == 1;
}

bool Candidate::interchangeable(const Position::State &position, const Position::ProbabilityResult &probability,
                                const probability::Probability::Pool &probabilities, probability::ObservedBoard::CellId lhs, probability::ObservedBoard::CellId rhs) {
    const probability::ObservedBoard::Result &board = position.board;
    const auto [lr, lc] = board.pos(lhs);
    const auto [rr, rc] = board.pos(rhs);
    if (std::abs(lr - rr) > 1 || std::abs(lc - rc) > 1) return false;
    auto matches = [&](int row, int col, int otherRow, int otherCol) {
        bool same = true;
        forEachAdjacent(row, col, board.cells.rows(), board.cells.cols(), [&](int r, int c) {
            const probability::ObservedBoard::CellId cell = board.id(r, c);
            if (!same || (std::abs(r - otherRow) <= 1 && std::abs(c - otherCol) <= 1)) return;
            same = probability::Probability().mineProbability(probability.boxes, probabilities, cell, position.basic, position.structure) == 1.0L;
        });
        return same;
    };
    return matches(lr, lc, rr, rc) && matches(rr, rc, lr, lc);
}

probability::ObservedBoard::CellId Candidate::Frontier::load(const Position::State &position, const Position::ProbabilityResult &probability,
                                                             const probability::Probability::Pool &probabilities, bool deep) {
    using CellId = probability::ObservedBoard::CellId;
    const CellId end = position.board.cells.rows() * position.board.cells.cols();
    CellId safe = end;
    if (deep && position.basic.unknownSum && probability.boxes.tCellProbability == 0.0L) safe = position.basic.firstT();
    knownSafe = 0;
    position.basic.safeCells([&](CellId cell) {
        if (deep) safe = std::min(safe, cell);
        else knownSafe += position.board.cells[0][cell] != probability::ObservedBoard::CellState::ForcedSafe;
    });
    cells.clear();
    probability.boxes.frontierCells(probabilities, position.structure, [&](CellId cell, long double mine) {
        if (deep && mine == 0.0L) safe = std::min(safe, cell);
        if (safe == end) cells.push_back({cell, mine});
    });
    if (safe != end) cells.clear();
    return safe;
}

int Candidate::condition(Position::State &position, Position::Pool &positions, const Frontier &frontier,
                         Move &candidate, span<Cell> later, bool needLinkedClears) {
    using CellState = probability::ObservedBoard::CellState;
    if (candidate.linkedClearsKnown) return 0;
    const long double mine = candidate.observation.probability[9];
    auto eligible = [&](const Cell &other) {
        return !other.removed && other.mine > 0.0L && other.mine < 1.0L && other.mine >= mine;
    };
    if (mine == 0.0L) {
        for (Cell &other : later)
            if (eligible(other)) other.removed = true;
        return 0;
    }
    if (mine == 1.0L) return 0;
    int first = 0;
    if (!needLinkedClears) {
        while (first < later.size && !eligible(later[first])) ++first;
        if (first == later.size) return 0;
    }
    // 只在局面池尾追加临时概率，保留已有的原盘概率及各搜索分支独立持有的概率。
    probability::Probability::Pool &children = positions.probabilities;
    const Position::Delta delta = Position().updateWithDelta(position, {candidate.cell, CellState::Hidden, CellState::ForcedMine}, positions);
    const Position::ProbabilityResult forced = Position().analyzeProbability(position, positions, children);
    if (Cancellation::Check().cancelled()) {
        Position().applyDelta(position, delta, positions, true);
        positions.popDelta(delta);
        return 0;
    }
    auto mineIfCandidateMine = [&](probability::ObservedBoard::CellId cell) {
        return probability::Probability().mineProbability(forced.boxes, children, cell, position.basic, position.structure);
    };
    for (int i = first; i < later.size; ++i) {
        Cell &other = later[i];
        if (eligible(other)) other.removed = mineIfCandidateMine(other.cell) == 1.0L;
    }
    candidate.linkedClears = frontier.knownSafe;
    for (int i = 0; i < frontier.cells.size; ++i) {
        const Frontier::Entry &other = frontier.cells[i];
        if (other.cell != candidate.cell)
            candidate.linkedClears += (other.mine - mine * mineIfCandidateMine(other.cell)) / (1.0L - mine) <= 1e-10L;
    }
    candidate.linkedClearsKnown = true;
    forced.release(children);
    Position().applyDelta(position, delta, positions, true);
    positions.popDelta(delta);
    return 1;
}

// 同一 Instance 的所有 H 格相连，T 格按八邻域连接。大小只计可用 T 格和入围的前沿格。
void Candidate::filterComponents(const Position::State &position, const Position::Pool &positions, bool allFreeMined, vector<Cell> &cells) {
    constexpr int spaceThreshold = 8;
    if (cells.size < 2 || cells.size + (allFreeMined ? 0 : position.basic.unknownSum) < spaceThreshold) return;
    using Mark = probability::Basic::Mark;
    const probability::ObservedBoard::Result &board = position.board;
    const probability::Structure::Result &structure = position.structure;
    const probability::Structure::Pool::Instances &instances = positions.structure.instances;
    const Mark *marks = position.basic.marks[0];
    Workspace &workspace = getWorkspace();
    vector<int> &component = workspace.component, &sizes = workspace.sizes, &pending = workspace.pending;
    const int rows = board.cells.rows(), cols = board.cells.cols();
    component.resize(rows * cols);
    std::fill_n(component.data, component.size, -1);
    sizes.clear();
    pending.clear();
    auto visit = [&](int row, int col) {
        const int cell = board.id(row, col);
        if (component[cell] >= 0) return;
        const int id = sizes.size - 1;
        if (marks[cell] == Mark::T) {
            component[cell] = id;
            pending.push_back(cell);
            if (!allFreeMined) ++sizes[id];
        } else if (marks[cell] == Mark::H) {
            const int index = structure.cellLoc[cell].instanceIndex;
            const probability::Structure::Instance &instance = instances.list[structure.instanceIds[index]];
            for (const vectorPool<int>::vector &box : instances.boxes.span(instance.boxes))
                for (int member : instances.cells.span(box)) {
                    component[member] = id;
                    pending.push_back(member);
                }
        }
    };
    for (int i = 0; i < cells.size; ++i) {
        const int cell = cells[i].cell;
        if (marks[cell] == Mark::S) continue;
        if (component[cell] < 0) {
            sizes.push_back(0);
            visit(cell / cols, cell % cols);
            while (pending.size != 0) {
                const int next = pending[--pending.size];
                forEachAdjacent(next / cols, next % cols, rows, cols, visit);
            }
        }
        if (marks[cell] == Mark::H) ++sizes[component[cell]];
    }
    for (int i = 0; i < sizes.size; ++i) {
        if (sizes[i] < spaceThreshold) continue;
        const Cell *end = std::remove_if(cells.data, cells.data + cells.size, [&](const Cell &cell) {
            return cell.mine != 0.0L && sizes[component[cell.cell]] < spaceThreshold;
        });
        cells.resize(end - cells.data);
        break;
    }
}

void Candidate::collect(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                         const probability::Probability::Pool &probabilities, const vector<probability::ObservedBoard::CellId> &detected,
                         int coarsePrefix, LongTermRisk::Pool *riskPool, Frontier &frontier, List &list, long long &nodes) {
    using CellId = probability::ObservedBoard::CellId;
    const bool root = riskPool != nullptr;
    list.observations.clear();
    vector<Cell> &cells = list.cells;
    // 可点格较多的逻辑块有优先权，雷率两档都需要足够的候选才停止扩围。
    constexpr long double selectionThreshold = 0.10L, selectionThreshold2 = 0.20L;
    cells.clear();

    const probability::ObservedBoard::Result &board = position.board;
    const CellId safe = frontier.load(position, probability, probabilities, !root);
    if (safe != board.cells.rows() * board.cells.cols()) {
        cells.push_back({safe, 0.0L, true, Range::First, false});
        return;
    }
    const probability::Basic::Result &basic = position.basic;
    const probability::Structure::Result &structure = position.structure;
    const long double offEdgeMine = probability.boxes.tCellProbability;
    const bool hasOffEdge = basic.unknownSum != 0 && offEdgeMine != 1.0L;
    auto isOffEdge = [&](probability::ObservedBoard::CellId cell) {
        return basic.marks[0][cell] == probability::Basic::Mark::T;
    };
    long double lowestBoardMine = basic.unknownSum == 0 ? 1.0L : offEdgeMine;
    bool shiftedThresholds = false;
    Workspace &workspace = getWorkspace();
    if (detected.size != 0) {
        for (int i = 0; i < (int)detected.size; ++i) {
            const probability::ObservedBoard::CellId cell = detected[i];
            const long double mine = probability::Probability().mineProbability(probability.boxes, probabilities, cell, basic, structure);
            cells.push_back({cell, mine, true, Range::First, false});
        }
    } else {
        if (root) {
            basic.safeCells([&](probability::ObservedBoard::CellId cell) { cells.push_back({cell, 0.0L, true, Range::First, false}); });
            if (cells.size != 0) lowestBoardMine = 0.0L;
        }
        for (int i = 0; i < frontier.cells.size; ++i) {
            const Frontier::Entry &entry = frontier.cells[i];
            if (entry.mine == 1.0L) continue;
            lowestBoardMine = std::min(lowestBoardMine, entry.mine);
            cells.push_back({entry.cell, entry.mine, true, Range::First, false});
        }
        if (root && lowestBoardMine > 0.0L && (hasOffEdge || cells.size)) {
            list.observationIndex.resize(board.cells.rows() * board.cells.cols());
            std::fill_n(list.observationIndex.data, list.observationIndex.size, -1);
            const Cancellation::Check check;
            bool foundLive = false;
            auto observe = [&](probability::ObservedBoard::CellId cell) {
                if (foundLive || check.cancelled()) return;
                probability::Observe::Result observation;
                Position().observe(position, probability, probabilities, cell, observation);
                if (check.cancelled()) return;
                ++nodes;
                list.observationIndex[cell] = list.observations.size;
                list.observations.push_back(observation);
                if (isDead(observation)) return;
                foundLive = true;
                shiftedThresholds = observation.probability[9] > lowestBoardMine;
                lowestBoardMine = observation.probability[9];
            };
            // T 格共享一个雷率，同雷率时优先检查。首格通常为活格，只在需要继续寻找时排序。
            auto earlier = [](const Cell &a, const Cell &b) {
                return a.mine != b.mine ? a.mine < b.mine : a.cell < b.cell;
            };
            const bool tFirst = hasOffEdge && offEdgeMine == lowestBoardMine;
            if (tFirst) basic.tCells(observe);
            else observe(std::min_element(cells.data, cells.data + cells.size, earlier)->cell);
            if (!foundLive && cells.size) {
                std::sort(cells.data, cells.data + cells.size, earlier);
                int next = tFirst ? 0 : 1;
                for (; next < cells.size && !foundLive && (!hasOffEdge || cells[next].mine < offEdgeMine); ++next) observe(cells[next].cell);
                if (!tFirst && hasOffEdge && !foundLive) basic.tCells(observe);
                for (; next < cells.size && !foundLive; ++next) observe(cells[next].cell);
            }
            if (check.cancelled()) return;
        }
        if (hasOffEdge) {
            const long double safetyGap = (1.0L - lowestBoardMine) * 0.95L - (1.0L - offEdgeMine);
            const bool offEdgeAllowed = lowestBoardMine != 0.0L && safetyGap < 0.0L;
            auto preferred = [&](CellId cell) { return basic.unknownSum < 30 || offEdgeCandidate(board, cell); };
            if (offEdgeAllowed) {
                basic.tCells([&](CellId cell) {
                    if (preferred(cell)) cells.push_back({cell, offEdgeMine, true, Range::First, false});
                });
            } else if (coarsePrefix && lowestBoardMine != 0.0L) {
                // T 格是否入围会改变参加连通块筛选的格，必须先判定。
                vector<CellId> &needed = workspace.needed;
                Grid<long double> &coarse = workspace.coarse;
                needed.clear();
                basic.tCells([&](CellId cell) { needed.push_back(cell); });
                LongTermRisk().score(position, positions, {coarsePrefix, 1}, needed, *riskPool, coarse);
                if (Cancellation::Check().cancelled()) return;
                for (int i = 0; i < needed.size; ++i) {
                    const CellId cell = needed[i];
                    if (coarse[0][cell] > safetyGap) cells.push_back({cell, offEdgeMine, preferred(cell), Range::First, false});
                }
            }
            // 全部 T 格都未入围时，沿用格号最小的可点 T 格。
            if (cells.size == 0) cells.push_back({basic.firstT(), offEdgeMine, true, Range::First, false});
        }
    }
    if (cells.size == 0) return;
    if (detected.size == 0) {
        filterComponents(position, positions, offEdgeMine == 1.0L, cells);
        const long double lowestMine = shiftedThresholds ? lowestBoardMine : std::min_element(cells.data, cells.data + cells.size, [](const Cell &a, const Cell &b) {
            return a.mine < b.mine;
        })->mine;
        const long double secondMineLimit = lowestBoardMine == 0.0L ? 0.0L : lowestBoardMine + selectionThreshold2;
        auto direct = [&](const Cell &cell) { return cell.mine - lowestMine <= selectionThreshold || isOffEdge(cell.cell); };
        const Grid<long double> *coarse = nullptr;
        if (coarsePrefix) {
            vector<CellId> &needed = workspace.needed;
            Grid<long double> &scores = workspace.coarse;
            needed.clear();
            for (int i = 0; i < cells.size; ++i)
                if (!direct(cells[i])) needed.push_back(cells[i].cell);
            if (needed.size) {
                LongTermRisk().score(position, positions, {coarsePrefix, 1}, needed, *riskPool, scores);
                if (Cancellation::Check().cancelled()) return;
                coarse = &scores;
            }
        }
        const long double cutoff = 1.0L - lowestBoardMine - selectionThreshold;
        for (int i = 0; i < (int)cells.size; ++i) {
            Cell &cell = cells[i];
            if (direct(cell)) continue;
            const long double compensation = coarse ? (*coarse)[0][cell.cell] : 0.0L;
            if (compensation > 0.0L && 1.0L - cell.mine + compensation > cutoff) continue;
            cell.range = cell.mine <= secondMineLimit ? Range::Second : Range::Fallback;
        }
    }
    // 支配剪枝只比较排在后面的格，同一档候选按雷率从低到高排。
    std::sort(cells.data, cells.data + cells.size, [](const Cell &a, const Cell &b) {
        if (a.range != b.range) return a.range < b.range;
        if (a.mine != b.mine) return a.mine < b.mine;
        if (a.preferred != b.preferred) return a.preferred;
        return a.cell < b.cell;
    });
}

} // 命名空间 mss::winrate
