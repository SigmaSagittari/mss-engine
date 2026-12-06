#include "game/position.h"

#include "core/algorithm/neighbors.h"
#include "core/compiler.h"

namespace mss {

void Position::Config::hash(U128Hasher &hasher) const {
    shapeSolver.hash(hasher);
}

struct Position::Workspace {
    vector<probability::ShapeSolver::DistributionId> distributionIds;
};

MSS_NOINLINE Position::Workspace &Position::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

void Position::Pool::clear() {
    probabilities.clear();
    distributions.clear();
    structure.clear();
    basic.clear();
    board.clear();
    ++probabilityVersion;
}

void Position::Pool::popDelta(const Delta &delta) {
    structure.deltas.added.pop_back(delta.structure.added);
    structure.deltas.removed.pop_back(delta.structure.removed);
    basic.changes.pop_back(delta.basic.changes);
    board.changes.pop_back(delta.board.changes);
}

Position::State::State(const probability::ObservedBoard::Result &board, const Config &config)
    : board(board), config_(config), remainingSafe_(0),
      pendingBoard{}, pendingBasic{}, probabilityVersion(0) {
    recountSafe();
}

void Position::State::recountSafe() {
    const int count = board.cells.rows() * board.cells.cols();
    remainingSafe_ = count - board.totalMines;
    for (int cell = 0; cell < count; ++cell)
        remainingSafe_ -= probability::ObservedBoard().isNumber(board.cells[0][cell]);
}

Position::State Position::analyze(const probability::ObservedBoard::Result &board, Pool &pool, const Config &config) {
    State result(board, config);
    probability::Basic().analyze(result.basic, result.board);
    probability::Structure().analyze(result.structure, result.board, result.basic, pool.structure);
    return result;
}

void Position::rebuild(State &result, Pool &pool) {
    pool.clear();
    result.recountSafe();
    result.pendingBoard = {};
    result.pendingBasic = {};
    result.probabilityVersion = 0;
    result.logicComponents.valid = false;
    probability::Basic().analyze(result.basic, result.board);
    probability::Structure().analyze(result.structure, result.board, result.basic, pool.structure);
}

Position::CheckedResult Position::analyzeChecked(const probability::ObservedBoard::Result &board, Pool &pool, const Config &config, probability::Probability::Pool &probabilityPool) {
    CheckedResult checked{{board, config}, CheckError::None, 0};
    State &result = checked.state;
    probability::Basic().analyze(result.basic, result.board);
    if (!probability::Basic().checkValid(result.board, result.basic)) {
        checked.error = CheckError::BasicConflict;
        return checked;
    }
    probability::Structure().analyze(result.structure, result.board, result.basic, pool.structure);

    Workspace &workspace = getWorkspace();
    vector<probability::ShapeSolver::DistributionId> &distributionIds = workspace.distributionIds;
    probability::ShapeSolver::DistributionPool &distributions = probabilityPool.distributions;
    analyzeDistributions(result, distributions, distributionIds);
    checked.totalWays = probability::Probability().countWays(distributionIds, result.board.totalMines - result.basic.mineSum, probabilityPool);

    // 分布全都非空却凑不出指定的总雷数时，才报总雷数冲突。
    if (checked.totalWays == 0.0L) {
        checked.error = CheckError::MineCountConflict;
        for (std::size_t i = 0; i < result.structure.instanceIds.size; ++i) {
            if (distributions.list[distributionIds[i]].ways.count == 0) {
                checked.error = CheckError::ComponentConflict;
                break;
            }
        }
    }
    return checked;
}

probability::ObservedBoard::Delta Position::updateBoard(State &state, const vector<probability::ObservedBoard::Delta::Change> &changes, probability::ObservedBoard::Pool &pool) {
    probability::ObservedBoard::Delta observed{pool.changes.push_back()};
    for (int i = 0; i < (int)changes.size; ++i) {
        const probability::ObservedBoard::Delta::Change &change = changes[i];
        state.remainingSafe_ += probability::ObservedBoard().isNumber(change.previous) - probability::ObservedBoard().isNumber(change.next);
        pool.changes.push_back(observed.changes, change);
    }
    probability::ObservedBoard().applyDelta(state.board, observed, pool);
    return observed;
}

void Position::update(State &result, const vector<probability::ObservedBoard::Delta::Change> &changes, Pool &pool) {
    if (changes.size == 0) return;
    const probability::ObservedBoard::Delta observed = updateBoard(result, changes, pool.board);
    const probability::Basic::Delta basic = probability::Basic().update(result.basic, result.board, observed, pool.basic);
    if (result.pendingBoard.changes.count == 0) {
        result.pendingBoard = observed;
        result.pendingBasic = basic;
    } else {
        result.pendingBoard.changes.count += observed.changes.count;
        result.pendingBasic.changes.count += basic.changes.count;
    }
    result.logicComponents.valid = false;
    result.probabilityVersion = 0;
}

void Position::updateStructure(State &result, Pool &pool) {
    if (result.pendingBoard.changes.count == 0) return;
    const probability::Structure::Delta structure = probability::Structure().update(result.structure, result.board, result.basic, pool.structure,
                                                          result.pendingBoard, result.pendingBasic, pool.basic);
    pool.popDelta({result.pendingBoard, result.pendingBasic, structure});
    result.pendingBoard = {};
    result.pendingBasic = {};
}

Position::Delta Position::updateWithDelta(State &result, const vector<probability::ObservedBoard::Delta::Change> &changes, Pool &pool) {
    updateStructure(result, pool);
    const int previousSafe = result.remainingSafe_;
    const probability::ObservedBoard::Delta observed = updateBoard(result, changes, pool.board);
    const probability::Basic::Delta basic = probability::Basic().update(result.basic, result.board, observed, pool.basic);
    const probability::Structure::Delta structure = probability::Structure().update(result.structure, result.board, result.basic, pool.structure, observed, basic, pool.basic);
    Delta delta{observed, basic, structure};
    if (observed.changes.count != 0) {
        delta.safeChange = result.remainingSafe_ - previousSafe;
        delta.probabilityVersion = result.probabilityVersion;
        LogicComponentResult &components = result.logicComponents;
        if (components.valid) delta.logicComponentVersion = components.version;
        components.valid = false;
        result.probabilityVersion = 0;
    }
    return delta;
}

void Position::applyDelta(State &result, const Delta &delta, const Pool &pool, bool reverse) {
    if (reverse) {
        probability::Structure().applyDelta(result.structure, delta.structure, pool.structure, true);
        probability::Basic().applyDelta(result.basic, delta.basic, pool.basic, true);
        probability::ObservedBoard().applyDelta(result.board, delta.board, pool.board, true);
    } else {
        probability::ObservedBoard().applyDelta(result.board, delta.board, pool.board);
        probability::Basic().applyDelta(result.basic, delta.basic, pool.basic);
        probability::Structure().applyDelta(result.structure, delta.structure, pool.structure);
    }
    if (delta.board.changes.count != 0) {
        result.remainingSafe_ += reverse ? -delta.safeChange : delta.safeChange;
        LogicComponentResult &components = result.logicComponents;
        // 临时变更期间没有覆盖原结果时，撤回可以继续使用它。
        components.valid = reverse && delta.logicComponentVersion != 0 && components.version == delta.logicComponentVersion;
        result.probabilityVersion = reverse ? delta.probabilityVersion : 0;
    }
}

void Position::analyzeDistributions(const State &result, probability::ShapeSolver::DistributionPool &pool, vector<probability::ShapeSolver::DistributionId> &distributionIds) {
    const probability::Structure::Result &structure = result.structure;
    const probability::Structure::Pool::Instances &instances = pool.shapes.instances;
    const probability::Basic::Result &basic = result.basic;
    distributionIds.resize(structure.instanceIds.size + (basic.unknownSum != 0));
    for (int i = 0; i < (int)structure.instanceIds.size; ++i) {
        const probability::Structure::Instance &instance = instances.list[structure.instanceIds[i]];
        distributionIds[i] = probability::ShapeSolver().analyze(instance, result.config_.shapeSolver, pool);
    }
    if (basic.unknownSum != 0)
        distributionIds[structure.instanceIds.size] = probability::ShapeSolver().analyzeFreeCells(basic.unknownSum, pool);
}

Position::ProbabilityResult Position::analyzeProbability(State &result, Pool &pool) {
    if (result.probabilityVersion == 0 || result.probabilityVersion != pool.probabilityVersion) {
        pool.probabilities.clear();
        pool.cachedProbability = analyzeProbability(result, pool, pool.probabilities);
        result.probabilityVersion = ++pool.probabilityVersion;
    }
    return pool.cachedProbability;
}

Position::ProbabilityResult Position::analyzeProbability(State &result, Pool &pool, probability::Probability::Pool &probabilities) {
    updateStructure(result, pool);
    Workspace &workspace = getWorkspace();
    vector<probability::ShapeSolver::DistributionId> &distributionIds = workspace.distributionIds;
    analyzeDistributions(result, probabilities.distributions, distributionIds);
    const probability::Probability::Result probability = probability::Probability().analyze(distributionIds, result.board.totalMines - result.basic.mineSum, probabilities);
    const probability::Probability::BoxResult boxes = probability::Probability().projectBoxes(probability, distributionIds, result.structure, probabilities);
    probabilities.blockProbabilities.pop_back(probability.probabilities);
    probabilities.blocks.pop_back(probability.blocks);
    return {boxes, probability.totalWays};
}

long double Position::countWaysUncached(const State &result, Pool &pool) {
    Workspace &workspace = getWorkspace();
    vector<probability::ShapeSolver::DistributionId> &distributionIds = workspace.distributionIds;
    analyzeDistributions(result, pool.distributions, distributionIds);
    return probability::Probability().countWays(distributionIds, result.board.totalMines - result.basic.mineSum, pool.probabilities);
}

long double Position::countWays(State &result, Pool &pool) {
    if (result.probabilityVersion != 0 && result.probabilityVersion == pool.probabilityVersion)
        return pool.cachedProbability.totalWays;
    updateStructure(result, pool);
    return countWaysUncached(result, pool);
}

bool Position::validBasicDelta(const probability::ObservedBoard::Result &board, const probability::Basic::Result &basic, const probability::Basic::Delta &delta, const probability::Basic::Pool &pool) {
    if (basic.mineSum > board.totalMines) return false;
    const int rows = board.cells.rows(), cols = board.cells.cols();
    auto validNumber = [&](int row, int col) {
        const probability::ObservedBoard::CellState state = board.cells[row][col];
        if (!probability::ObservedBoard().isNumber(state)) return true;
        int remaining = probability::ObservedBoard().numberValue(state), hidden = 0;
        forEachAdjacent(row, col, rows, cols, [&](int r, int c) {
            const probability::Basic::Mark mark = basic.marks[r][c];
            remaining -= mark == probability::Basic::Mark::F;
            hidden += mark == probability::Basic::Mark::H || mark == probability::Basic::Mark::T;
        });
        return remaining >= 0 && remaining <= hidden;
    };
    for (const probability::Basic::Delta::Change &change : pool.changes.span(delta.changes)) {
        const auto [row, col] = board.pos(change.cell);
        if (!validNumber(row, col)) return false;
        if (change.previous == change.next) continue;
        bool valid = true;
        forEachAdjacent(row, col, rows, cols, [&](int r, int c) { valid = valid && validNumber(r, c); });
        if (!valid) return false;
    }
    return true;
}

long double Position::countWays(State &result, const vector<probability::ObservedBoard::Delta::Change> &changes, Pool &pool) {
    if (changes.size == 0) return countWays(result, pool);
    updateStructure(result, pool);
    const int previousSafe = result.remainingSafe_;
    const probability::ObservedBoard::Delta observed = updateBoard(result, changes, pool.board);
    const probability::Basic::Delta basic = probability::Basic().update(result.basic, result.board, observed, pool.basic);
    long double ways = 0.0L;
    if (validBasicDelta(result.board, result.basic, basic, pool.basic)) {
        const probability::Structure::Delta structure = probability::Structure().update(result.structure, result.board, result.basic, pool.structure, observed, basic, pool.basic);
        ways = countWaysUncached(result, pool);
        probability::Structure().applyDelta(result.structure, structure, pool.structure, true);
        pool.structure.deltas.added.pop_back(structure.added);
        pool.structure.deltas.removed.pop_back(structure.removed);
    }
    probability::Basic().applyDelta(result.basic, basic, pool.basic, true);
    probability::ObservedBoard().applyDelta(result.board, observed, pool.board, true);
    result.remainingSafe_ = previousSafe;
    pool.basic.changes.pop_back(basic.changes);
    pool.board.changes.pop_back(observed.changes);
    return ways;
}

void Position::observe(const State &position, const ProbabilityResult &probability, const probability::Probability::Pool &probabilities,
                       probability::ObservedBoard::CellId cell, probability::Observe::Result &result) {
    probability::Observe().observe(position.board, position.basic, position.structure, probability.boxes, probability.totalWays,
                      probabilities, position.config_.shapeSolver, cell, result);
}

const Position::LogicComponentResult &Position::analyzeLogicComponents(State &result, Pool &pool) {
    updateStructure(result, pool);
    LogicComponentResult &components = result.logicComponents;
    if (!components.valid) {
        probability::LogicComponent().analyze(components.result, result.board, result.basic, result.structure, pool.structure.instances, components.pool);
        components.version = ++pool.logicComponentVersion;
        components.valid = true;
    }
    return components;
}

void Position::groupMineCounts(State &result, Pool &pool, probability::ObservedBoard::CellId cell, Group group, vector<MineCount> &counts) {
    counts.resize(0);
    updateStructure(result, pool);
    const int instanceIndex = result.structure.cellLoc[cell].instanceIndex;
    Workspace &workspace = getWorkspace();
    vector<probability::ShapeSolver::DistributionId> &ids = workspace.distributionIds;
    const probability::ShapeSolver::Config &config = result.config_.shapeSolver;
    probability::ShapeSolver::DistributionPool &distributions = pool.distributions;
    int blockIndex = instanceIndex;
    if (group == Group::StructureInstance) {
        if (instanceIndex < 0) return;
        analyzeDistributions(result, distributions, ids);
    } else {
        const auto [row, col] = result.board.pos(cell);
        if (instanceIndex < 0 && result.basic.marks[row][col] != probability::Basic::Mark::T) return;
        const LogicComponentResult &components = analyzeLogicComponents(result, pool);
        ids.resize(0);
        int outsideT = result.basic.unknownSum;
        for (int i = 0; i < (int)components.result.components.size; ++i) {
            const probability::LogicComponent::Result::Component &component = components.result.components[i];
            auto containsCell = [&] {
                if (instanceIndex >= 0) {
                    for (probability::Structure::InstanceId id : components.pool.instanceIds.span(component.instanceIds))
                        if (id == result.structure.instanceIds[instanceIndex]) return true;
                } else {
                    for (probability::ObservedBoard::CellId id : components.pool.tCells.span(component.tCells))
                        if (id == cell) return true;
                }
                return false;
            };
            if (containsCell()) {
                blockIndex = ids.size;
                ids.push_back(probability::ShapeSolver().analyzeComponent(component, components.pool, config, distributions));
                outsideT -= component.tCells.count;
            } else {
                for (probability::Structure::InstanceId id : components.pool.instanceIds.span(component.instanceIds))
                    ids.push_back(probability::ShapeSolver().analyze(pool.structure.instances.list[id], config, distributions));
            }
        }
        if (outsideT != 0) ids.push_back(probability::ShapeSolver().analyzeFreeCells(outsideT, distributions));
    }

    probability::Probability::Pool &probabilities = pool.probabilities;
    const probability::Probability::Result probability = probability::Probability().analyze(ids, result.board.totalMines - result.basic.mineSum, probabilities);
    const probability::Probability::Result::Block &block = probabilities.blocks.span(probability.blocks)[blockIndex];
    const probability::ShapeSolver::DistributionId selected = ids[blockIndex];
    ids.resize(1);
    ids[0] = selected;
    int mines = block.start;
    for (long double chance : probabilities.blockProbabilities.span(block.probabilities)) {
        if (chance != 0.0L) counts.push_back({mines, probability::Probability().countWays(ids, mines, probabilities), chance});
        ++mines;
    }
    probabilities.blockProbabilities.pop_back(probability.probabilities);
    probabilities.blocks.pop_back(probability.blocks);
}

} // 命名空间 mss
