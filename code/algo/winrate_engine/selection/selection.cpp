#include "algo/winrate_engine/selection/selection.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "core/algorithm/neighbors.h"
#include "core/assert.h"
#include "core/datastructure/span.h"
#include "core/compiler.h"

namespace mss::winrate {

struct Selection::Workspace {
    static constexpr long double progressContribution = 0.001L;

    struct Cell {
        probability::ObservedBoard::CellId cell;
        long double mine;
        bool preferred;
        Range range;
        bool removed;
    };
    struct FrontierCell { probability::ObservedBoard::CellId cell; long double mine; };

    vector<Cell> cells;
    vector<probability::ObservedBoard::CellId> accepted;
    vector<FrontierCell> frontier;
    vector<int> cellComponents, componentSizes;
    vector<probability::ObservedBoard::Delta::Change> changes;
    vector<long double> lowest;
};

MSS_NOINLINE Selection::Workspace &Selection::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

bool Selection::offEdgeCandidate(const probability::ObservedBoard::Result &board, probability::ObservedBoard::CellId cell) {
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

bool Selection::isDead(const probability::Observe::Result &observation) {
    int digits = 0;
    for (int digit = 0; digit <= 8; ++digit) digits += observation.probability[digit] != 0.0L;
    return digits == 1;
}

bool Selection::interchangeable(const Position::State &position, const Position::ProbabilityResult &probability,
                                const probability::Probability::Pool &probabilities, probability::ObservedBoard::CellId lhs, probability::ObservedBoard::CellId rhs) {
    const probability::ObservedBoard::Result &board = position.board;
    const auto [lr, lc] = board.pos(lhs);
    const auto [rr, rc] = board.pos(rhs);
    if (std::abs(lr - rr) > 1 || std::abs(lc - rc) > 1) return false;
    auto matches = [&](int row, int col, int otherRow, int otherCol, probability::ObservedBoard::CellId other) {
        bool same = true;
        forEachAdjacent(row, col, board.cells.rows(), board.cells.cols(), [&](int r, int c) {
            const probability::ObservedBoard::CellId cell = board.id(r, c);
            if (cell == other || (std::abs(r - otherRow) <= 1 && std::abs(c - otherCol) <= 1)) return;
            same &= probability::Probability().mineProbability(probability.boxes, probabilities, cell, board, position.basic, position.structure) == 1.0L;
        });
        return same;
    };
    return matches(lr, lc, rr, rc, rhs) && matches(rr, rc, lr, lc, lhs);
}

template <typename FrontierCell>
void Selection::frontier(const Position::State &position, const Position::ProbabilityResult &probability,
                        const probability::Probability::Pool &probabilities, vector<FrontierCell> &cells, int &knownSafe) {
    knownSafe = 0;
    position.basic.safeCells([&](probability::ObservedBoard::CellId cell) {
        const auto [row, col] = position.board.pos(cell);
        knownSafe += position.board.cells[row][col] != probability::ObservedBoard::CellState::ForcedSafe;
    });
    cells.resize(0);
    probability.boxes.frontierCells(probabilities, position.structure, [&](probability::ObservedBoard::CellId cell, long double mine) {
        cells.push_back({cell, mine});
    });
}

template <typename Cell, typename FrontierCell>
int Selection::condition(Position::State &position, Position::Pool &positions, Candidate &candidate,
                         span<Cell> following, Range lastRange, int knownSafe, const vector<FrontierCell> &frontier,
                         probability::Probability::Pool &children, vector<probability::ObservedBoard::Delta::Change> &changes) {
    using CellState = probability::ObservedBoard::CellState;
    const long double mine = candidate.observation.probability[9];
    changes.resize(0);
    changes.push_back({candidate.cell, CellState::Hidden, CellState::ForcedMine});
    const Position::Delta delta = Position().updateWithDelta(position, changes, positions);
    const vectorPool<long double>::vector tail = children.boxProbabilities.push_back();
    const Position::ProbabilityResult forced = Position().analyzeProbability(position, positions, children);
    auto mineIfCandidateMine = [&](probability::ObservedBoard::CellId cell) {
        return probability::Probability().mineProbability(forced.boxes, children, cell, position.board, position.basic, position.structure);
    };
    for (Cell &other : following)
        if (!other.removed && other.range <= lastRange && other.mine > 0.0L && other.mine < 1.0L && other.mine >= mine)
            other.removed = mineIfCandidateMine(other.cell) == 1.0L;
    candidate.linkedClears = knownSafe;
    for (int i = 0; i < (int)frontier.size; ++i) {
        const FrontierCell &other = frontier[i];
        if (other.cell != candidate.cell)
            candidate.linkedClears += (other.mine - mine * mineIfCandidateMine(other.cell)) / (1.0L - mine) <= 1e-10L;
    }
    candidate.linkedClearsKnown = true;
    children.instanceBoxes.pop_back(forced.boxes.instanceBoxes);
    children.boxProbabilities.pop_back(tail);
    Position().applyDelta(position, delta, positions, true);
    positions.popDelta(delta);
    return 1;
}

template <bool Root, typename Cell>
void Selection::collect(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                         const probability::Probability::Pool &probabilities, const vector<probability::ObservedBoard::CellId> &detected,
                         const Grid<long double> &coarse, vector<Cell> &cells, long long &nodes) {
    // 可点格较多的逻辑块有优先权，雷率两档都需要足够的候选才停止扩围。
    constexpr int spaceThreshold = 8;
    constexpr long double selectionThreshold = 0.10L, selectionThreshold2 = 0.20L;
    cells.resize(0);

    const probability::ObservedBoard::Result &board = position.board;
    const probability::Basic::Result &basic = position.basic;
    const probability::Structure::Result &structure = position.structure;
    const long double offEdgeMine = probability.boxes.tCellProbability;
    const bool hasOffEdge = basic.unknownSum != 0 && offEdgeMine != 1.0L;
    auto isOffEdge = [&](probability::ObservedBoard::CellId cell) {
        const auto [row, col] = board.pos(cell);
        return basic.marks[row][col] == probability::Basic::Mark::T;
    };
    const bool useLongTermRisk = coarse.rows() != 0 && coarse.cols() != 0;
    long double lowestBoardMine = basic.unknownSum == 0 ? 1.0L : offEdgeMine;
    bool shiftedThresholds = false;
    auto influence = [&](probability::ObservedBoard::CellId cell) { return coarse[0][cell]; };
    auto longTermRiskCandidate = [&](probability::ObservedBoard::CellId cell, long double mine) {
        if (!useLongTermRisk) return false;
        const long double compensation = influence(cell);
        const long double cutoff = 1.0L - lowestBoardMine - selectionThreshold;
        return compensation > 0.0L && 1.0L - mine + compensation > cutoff;
    };
    if (detected.size != 0) {
        for (int i = 0; i < (int)detected.size; ++i) {
            const probability::ObservedBoard::CellId cell = detected[i];
            const long double mine = probability::Probability().mineProbability(probability.boxes, probabilities, cell, board, basic, structure);
            cells.push_back({cell, mine, true, Range::First, false});
        }
    } else {
        basic.safeCells([&](probability::ObservedBoard::CellId cell) { cells.push_back({cell, 0.0L, true, Range::First, false}); });
        if (cells.size != 0) lowestBoardMine = 0.0L;
        probability.boxes.frontierCells(probabilities, structure, [&](probability::ObservedBoard::CellId cell, long double mine) {
            if (mine == 1.0L) return;
            lowestBoardMine = std::min(lowestBoardMine, mine);
            cells.push_back({cell, mine, true, Range::First, false});
        });
        if constexpr (Root) if (lowestBoardMine > 0.0L) {
            if (cells.size > 1) std::sort(cells.data, cells.data + cells.size, [](const Cell &a, const Cell &b) {
                return a.mine != b.mine ? a.mine < b.mine : a.cell < b.cell;
            });
            bool foundLive = false;
            auto observe = [&](probability::ObservedBoard::CellId cell) {
                if (foundLive) return;
                probability::Observe::Result observation;
                Position().observe(position, probability, probabilities, cell, observation);
                ++nodes;
                if (isDead(observation)) return;
                foundLive = true;
                shiftedThresholds = observation.probability[9] > lowestBoardMine;
                lowestBoardMine = observation.probability[9];
            };
            // T 格共享一个雷率，在雷率更高的前沿格之前检查。
            int next = 0;
            for (; next < (int)cells.size && !foundLive && (!hasOffEdge || cells[next].mine < offEdgeMine); ++next) observe(cells[next].cell);
            if (hasOffEdge && !foundLive) basic.tCells(observe);
            for (; next < (int)cells.size && !foundLive; ++next) observe(cells[next].cell);
        }
        if (hasOffEdge) {
            const long double safetyGap = (1.0L - lowestBoardMine) * 0.95L - (1.0L - offEdgeMine);
            const bool offEdgeAllowed = lowestBoardMine != 0.0L && safetyGap < 0.0L;
            const bool compensateT = useLongTermRisk && lowestBoardMine != 0.0L && safetyGap >= 0.0L;
            if (offEdgeAllowed || compensateT)
                basic.tCells([&](probability::ObservedBoard::CellId cell) {
                    const bool preferred = basic.unknownSum < 30 || offEdgeCandidate(board, cell);
                    const bool compensated = compensateT && influence(cell) > safetyGap;
                    if ((offEdgeAllowed && preferred) || compensated)
                        cells.push_back({cell, offEdgeMine, preferred, Range::First, false});
                });
            // 全部 T 格都未入围时，沿用格号最小的可点 T 格。
            if (cells.size == 0) cells.push_back({basic.firstT(), offEdgeMine, true, Range::First, false});
        }
    }
    if (cells.size == 0) return;
    if (detected.size == 0) {
        const Position::LogicComponentResult &components = Position().analyzeLogicComponents(position, positions);
        const probability::Structure::Pool::Instances &instances = positions.structure.instances;
        Workspace &workspace = getWorkspace();
        vector<int> &cellComponents = workspace.cellComponents;
        vector<int> &componentSizes = workspace.componentSizes;
        cellComponents.resize(board.cells.rows() * board.cells.cols());
        std::fill_n(cellComponents.data, cellComponents.size, -1); // 不在 LogicComponent 中的格子。
        componentSizes.resize(components.result.components.size);
        for (int i = 0; i < (int)components.result.components.size; ++i) {
            const probability::LogicComponent::Result::Component &component = components.result.components[i];
            // 可点的 T 格都计入块大小，包括前面筛掉的 T 格。
            componentSizes[i] = offEdgeMine == 1.0L ? 0 : component.tCells.count;
            for (probability::Structure::InstanceId id : components.pool.instanceIds.span(component.instanceIds))
                for (const vectorPool<probability::Structure::CellId>::vector &box : instances.boxes.span(instances.list[id].boxes))
                    for (probability::Structure::CellId cell : instances.cells.span(box)) cellComponents[cell] = i;
            for (probability::ObservedBoard::CellId cell : components.pool.tCells.span(component.tCells)) cellComponents[cell] = i;
        }
        for (int i = 0; i < (int)cells.size; ++i) {
            const probability::ObservedBoard::CellId cell = cells[i].cell;
            const int component = cellComponents[cell];
            if (component >= 0 && !isOffEdge(cell)) ++componentSizes[component];
        }
        if (std::any_of(cells.data, cells.data + cells.size, [&](const Cell &cell) {
            const int component = cellComponents[cell.cell];
            return component >= 0 && componentSizes[component] >= spaceThreshold;
        })) {
            const Cell *end = std::remove_if(cells.data, cells.data + cells.size, [&](const Cell &cell) {
                const int component = cellComponents[cell.cell];
                return cell.mine != 0.0L && componentSizes[component] < spaceThreshold;
            });
            cells.resize(end - cells.data);
        }
        const long double lowestMine = shiftedThresholds ? lowestBoardMine : std::min_element(cells.data, cells.data + cells.size, [](const Cell &a, const Cell &b) {
            return a.mine < b.mine;
        })->mine;
        const long double secondMineLimit = lowestBoardMine == 0.0L ? 0.0L : lowestBoardMine + selectionThreshold2;
        for (int i = 0; i < (int)cells.size; ++i) {
            Cell &cell = cells[i];
            if (cell.mine - lowestMine <= selectionThreshold || isOffEdge(cell.cell) || longTermRiskCandidate(cell.cell, cell.mine)) continue;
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

void Selection::root(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                     const vector<probability::ObservedBoard::CellId> &detected, const Grid<long double> &coarse, Candidates &result) {
    Workspace &workspace = getWorkspace();
    vector<Workspace::Cell> &cells = workspace.cells;
    vector<Workspace::FrontierCell> &frontierCells = workspace.frontier;
    vector<probability::ObservedBoard::Delta::Change> &changes = workspace.changes;
    probability::Probability::Pool &probabilities = positions.probabilities;
    int knownSafe = 0;
    bool haveFrontier = false;
    result.cells.resize(0);
    result.nodes = 0;
    collect<true>(position, positions, probability, probabilities, detected, coarse, cells, result.nodes);
    bool onlyDead = false;
    Range range = Range::First;
    for (int i = 0; i < (int)cells.size; ++i) {
        const Workspace::Cell &cell = cells[i];
        if (cell.range != range) {
            if (result.cells.size >= 2) break;
            range = cell.range;
        }
        if (cell.removed) continue;
        probability::Observe::Result observation;
        Position().observe(position, probability, probabilities, cell.cell, observation);
        Candidate candidate{cell.cell, observation, 0, false};
        ++result.nodes;
        if (detected.size == 0 && cell.mine != 0.0L && isDead(candidate.observation)) {
            if (result.cells.size == 0) {
                result.cells.push_back(candidate);
                onlyDead = true;
            }
            continue;
        }
        // 沿用旧版规则：普通候选全是死格时，留一个可点的格。
        if (onlyDead) {
            result.cells.resize(0);
            onlyDead = false;
        }
        if (std::any_of(result.cells.data, result.cells.data + result.cells.size, [&](const Candidate &other) {
            return interchangeable(position, probability, probabilities, candidate.cell, other.cell);
        })) continue;
        if (range != Range::Fallback) {
            const long double mine = candidate.observation.probability[9];
            const Range lastRange = result.cells.size == 0 ? Range::Fallback : range;
            const span<Workspace::Cell> following(cells.data + i + 1, (int)cells.size - i - 1);
            auto comparable = [&](const Workspace::Cell &other) {
                return !other.removed && other.range <= lastRange && other.mine > 0.0L && other.mine < 1.0L && other.mine >= mine;
            };
            if (mine == 0.0L) {
                for (Workspace::Cell &other : following)
                    if (comparable(other)) other.removed = true;
            } else if (mine != 1.0L && std::any_of(following.begin(), following.end(), comparable)) {
                if (!haveFrontier) {
                    frontier(position, probability, probabilities, frontierCells, knownSafe);
                    haveFrontier = true;
                }
                result.nodes += condition(position, positions, candidate, following, lastRange, knownSafe, frontierCells, probabilities, changes);
            }
        }
        result.cells.push_back(candidate);
        if (range == Range::Fallback && result.cells.size >= 2) break;
    }
}

void Selection::requested(const Position::State &position, const Position::Pool &positions,
                          const Position::ProbabilityResult &probability, const vector<probability::ObservedBoard::CellId> &cells,
                          Candidates &result) {
    result.cells.resize(0);
    result.nodes = cells.size;
    for (int i = 0; i < (int)cells.size; ++i) {
        const probability::ObservedBoard::CellId cell = cells[i];
        probability::Observe::Result observation;
        Position().observe(position, probability, positions.probabilities, cell, observation);
        result.cells.push_back({cell, observation, 0, false});
    }
}

bool Selection::evaluate(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                         const Candidate &candidate, bool prune, long double floor, probability::Probability::Pool &children,
                         vector<probability::ObservedBoard::Delta::Change> &changes, vector<long double> &lowest, Evaluation &result) {
    using CellState = probability::ObservedBoard::CellState;
    using CellId = probability::ObservedBoard::CellId;
    vectorPool<Evaluation::Outcome> &outcomes = result.outcomes;
    const long double (&digitProbability)[10] = candidate.observation.probability;
    const long double mine = digitProbability[9];
    Evaluation::Move move{candidate.cell, 0.0L, 1.0L, outcomes.push_back()};
    if (mine == 1.0L) {
        result.moves.push_back(move);
        return true;
    }

    const int remaining = position.remainingSafe();
    long double contributions[9]{}, progressByDigit[9]{};
    int evaluated = 0;
    auto score = [&](bool bound) {
        long double value = 0.0L, progress = 0.0L;
        // 固定求和顺序；估算上界时，未算的数字按满分和有推进计。
        for (int digit = 0; digit <= 8; ++digit) {
            if (evaluated & (1 << digit)) {
                value += contributions[digit];
                progress += progressByDigit[digit];
            } else if (bound) {
                value += digitProbability[digit];
                progress += digitProbability[digit];
            }
        }
        return std::pair{value, 1.0L + (mine == 0.0L ? 0.0L : progress * Workspace::progressContribution)};
    };
    auto pruned = [&]() {
        if (!prune) return false;
        const auto [value, multiplier] = score(true);
        return value * multiplier < floor;
    };
    const auto [row, col] = position.board.pos(candidate.cell);
    const CellState previous = position.board.cells[row][col];
    auto reveal = [&](CellState next) {
        changes.resize(0);
        changes.push_back({candidate.cell, previous, next});
        return Position().updateWithDelta(position, changes, positions);
    };
    const vectorPool<long double>::vector boxTail = children.boxProbabilities.push_back();
    const vectorPool<vectorPool<long double>::vector>::vector instanceTail = children.instanceBoxes.push_back();
    const int linkedClears = candidate.linkedClears;

    int order[9], count = 0;
    for (int digit = 0; digit <= 8; ++digit) {
        if (digitProbability[digit] == 0.0L) continue;
        int i = count++;
        while (i > 0 && digitProbability[order[i - 1]] < digitProbability[digit]) {
            order[i] = order[i - 1];
            --i;
        }
        order[i] = digit;
    }
    for (int i = 0; i < count; ++i) {
        const int digit = order[i];
        const Position::Delta delta = reveal(CellState(digit));
        const Position::ProbabilityResult child = Position().analyzeProbability(position, positions, children);
        ++result.nodes;
        child.boxes.lowestProbabilities(children, position.structure, 2, lowest);
        const long double offEdge = position.basic.unknownSum != 0 ? 1.0L - child.boxes.tCellProbability : 0.0L;
        const long double best = std::max(lowest.size > 0 ? 1.0L - lowest[0] : 0.0L, offEdge);
        const long double second = std::max(lowest.size > 1 ? 1.0L - lowest[1] : 0.0L, offEdge);
        int known = 0;
        position.basic.safeCells([&](CellId) { ++known; });
        const long double value = remaining == 1 || known > 1 ? 1.0L : known == 1 ? (4.0L + best) / 5.0L : (4.0L * best + second) / 5.0L;
        child.boxes.frontierCells(children, position.structure, [&](CellId, long double p) { known += p == 0.0L; });
        contributions[digit] = digitProbability[digit] * value;
        if (mine != 0.0L && known > linkedClears) progressByDigit[digit] = digitProbability[digit];
        evaluated |= 1 << digit;
        const int offEdgeClears = child.boxes.tCellProbability == 0.0L ? position.basic.unknownSum : 0;
        outcomes.push_back(move.outcomes, {delta, child, child.totalWays / probability.totalWays, value, digit, known + offEdgeClears});
        Position().applyDelta(position, delta, positions, true);
        if (pruned()) {
            for (const Evaluation::Outcome &outcome : outcomes.reverseSpan(move.outcomes)) positions.popDelta(outcome.delta);
            outcomes.pop_back(move.outcomes);
            children.instanceBoxes.pop_back(instanceTail);
            children.boxProbabilities.pop_back(boxTail);
            return false;
        }
    }
    const auto [value, multiplier] = score(false);
    move.value = value;
    move.progressMultiplier = multiplier;
    result.moves.push_back(move);
    return true;
}

void Selection::evaluateRoot(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                             const Candidates &candidates, probability::Probability::Pool &children, Evaluation &result) {
    Workspace &workspace = getWorkspace();
    vector<Workspace::FrontierCell> &frontierCells = workspace.frontier;
    vector<probability::ObservedBoard::Delta::Change> &changes = workspace.changes;
    vector<long double> &lowest = workspace.lowest;
    result.moves.resize(0);
    result.outcomes.data.resize(0);
    result.nodes = 0;
    int knownSafe = 0;
    bool haveFrontier = false;
    for (int i = 0; i < (int)candidates.cells.size; ++i) {
        Candidate candidate = candidates.cells[i];
        const long double mine = candidate.observation.probability[9];
        if (mine != 0.0L && mine != 1.0L && !candidate.linkedClearsKnown) {
            if (!haveFrontier) {
                frontier(position, probability, positions.probabilities, frontierCells, knownSafe);
                haveFrontier = true;
            }
            result.nodes += condition(position, positions, candidate, span<Workspace::Cell>(), Range::Fallback, knownSafe,
                                      frontierCells, children, changes);
        }
        evaluate(position, positions, probability, candidate, false, 0.0L, children, changes, lowest, result);
    }
}

void Selection::deep(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                     const probability::Probability::Pool &probabilities, probability::Probability::Pool &children, int width, Evaluation &result) {
    using CellId = probability::ObservedBoard::CellId;
    Workspace &workspace = getWorkspace();
    vector<Workspace::Cell> &cells = workspace.cells;
    vector<CellId> &accepted = workspace.accepted;
    vector<Workspace::FrontierCell> &frontierCells = workspace.frontier;
    vector<probability::ObservedBoard::Delta::Change> &changes = workspace.changes;
    vector<long double> &lowest = workspace.lowest;
    result.moves.resize(0);
    result.outcomes.data.resize(0);
    result.nodes = 0;
    accepted.resize(0);
    const CellId beyondBoard = position.board.cells.rows() * position.board.cells.cols();
    CellId safe = beyondBoard;
    auto considerSafe = [&](CellId cell) { safe = std::min(safe, cell); };
    position.basic.safeCells(considerSafe);
    probability.boxes.frontierCells(probabilities, position.structure, [&](CellId cell, long double mine) {
        if (mine == 0.0L) considerSafe(cell);
    });
    if (position.basic.unknownSum != 0 && probability.boxes.tCellProbability == 0.0L)
        considerSafe(position.basic.firstT());
    const bool safeOnly = safe != beyondBoard;
    if (safeOnly) {
        cells.resize(1);
        cells[0] = {safe, 0.0L, true, Range::First, false};
    } else collect<false>(position, positions, probability, probabilities, {}, {}, cells, result.nodes);

    Range range = Range::First;
    const int end = cells.size;
    int deadIndex = end, knownSafe = 0;
    bool haveFrontier = false;
    probability::Observe::Result deadObservation;
    auto score = [](const Evaluation::Move &move) { return move.value * move.progressMultiplier; };
    auto consider = [&](Candidate &candidate, span<Workspace::Cell> following, Range lastRange) {
        const long double mine = candidate.observation.probability[9];
        const int limit = mine == 0.0L ? 1 : width;
        const bool prune = (int)result.moves.size == limit;
        const long double floor = prune ? score(result.moves[limit - 1]) : 0.0L;
        if (prune) {
            long double safety = 0.0L;
            for (int digit = 0; digit <= 8; ++digit) safety += candidate.observation.probability[digit];
            if (safety * (1.0L + safety * Workspace::progressContribution) < floor) return;
        }
        if (mine != 0.0L && mine != 1.0L) {
            if (!haveFrontier) {
                frontier(position, probability, probabilities, frontierCells, knownSafe);
                haveFrontier = true;
            }
            result.nodes += condition(position, positions, candidate, following, lastRange, knownSafe, frontierCells, children, changes);
        } else if (mine == 0.0L) {
            for (Workspace::Cell &other : following)
                if (!other.removed && other.range <= lastRange && other.mine > 0.0L && other.mine < 1.0L) other.removed = true;
        }
        if (!evaluate(position, positions, probability, candidate, prune, floor, children, changes, lowest, result)) return;
        const Evaluation::Move evaluated = result.moves[result.moves.size - 1];
        const long double value = score(evaluated);
        int insertion = (int)result.moves.size - 1;
        while (insertion > 0) {
            const Evaluation::Move &before = result.moves[insertion - 1];
            if (score(before) > value || (score(before) == value && before.cell < evaluated.cell)) break;
            result.moves[insertion--] = before;
        }
        result.moves[insertion] = evaluated;
        if ((int)result.moves.size > limit) result.moves.resize(limit);
    };
    for (int i = 0; i < end; ++i) {
        const Workspace::Cell &cell = cells[i];
        if (cell.range != range && accepted.size >= 2) break;
        range = cell.range;
        if (cell.removed && accepted.size >= 2) {
            // 后面与本格互换的候选也是活格，故无需再观察。
            accepted.push_back(cell.cell);
            continue;
        }
        probability::Observe::Result observation;
        Position().observe(position, probability, probabilities, cell.cell, observation);
        ++result.nodes;
        if (!safeOnly && isDead(observation)) {
            if (accepted.size == 0 && deadIndex == end) {
                deadIndex = i;
                deadObservation = observation;
            }
            continue;
        }
        if (std::any_of(accepted.data, accepted.data + accepted.size, [&](CellId other) {
            return interchangeable(position, probability, probabilities, cell.cell, other);
        })) continue;
        accepted.push_back(cell.cell);
        if (!cell.removed) {
            Candidate candidate{cell.cell, observation, 0, false};
            const Range lastRange = accepted.size >= 2 ? range : Range::Fallback;
            const span<Workspace::Cell> following = !safeOnly && range != Range::Fallback
                ? span<Workspace::Cell>(cells.data + i + 1, end - i - 1) : span<Workspace::Cell>();
            consider(candidate, following, lastRange);
        }
        if (range == Range::Fallback) break;
    }
    if (accepted.size == 0) {
        assert_(deadIndex != end, "Anytime 未结束的子局面应有候选格");
        Candidate candidate{cells[deadIndex].cell, deadObservation, 0, false};
        consider(candidate, span<Workspace::Cell>(), Range::Fallback);
    }
}

} // 命名空间 mss::winrate
