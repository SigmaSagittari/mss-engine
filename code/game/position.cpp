#include "game/position.h"

#include <algorithm>

#include "core/algorithm/neighbors.h"
#include "core/compiler.h"

namespace mss {

struct Position::Workspace {
    Enumeration enumeration;
    vector<probability::ObservedBoard::Delta::Change> confirmations;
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
    deltas.clear();
    ++probabilityVersion;
}

void Position::ProbabilityResult::release(probability::Probability::Pool &pool) const {
    pool.truncate(boxes.instanceBoxes.offset);
}

void Position::DeltaPool::clear() {
    board.clear();
    basic.clear();
    structure.added.data.clear();
    structure.removed.data.clear();
}

void Position::DeltaPool::pop(const Delta &delta) {
    structure.added.pop_back(delta.structure.added);
    structure.removed.pop_back(delta.structure.removed);
    basic.changes.pop_back(delta.basic.changes);
    board.changes.pop_back(delta.board.changes);
}

Position::State::State(const probability::ObservedBoard::Result &board)
    : board(board), opens(0), remainingSafe_(0),
      probabilityVersion(0) {
    flags.resize(board.cells.rows() * board.cells.cols());
    usedFlags.resize(board.cells.rows() * board.cells.cols());
    recountSafe();
}

void Position::State::recountSafe() {
    const int count = board.cells.rows() * board.cells.cols();
    remainingSafe_ = count - board.totalMines;
    for (int cell = 0; cell < count; ++cell)
        remainingSafe_ -= probability::ObservedBoard().isNumber(board.cells[0][cell]);
}

Position::State Position::analyze(const probability::ObservedBoard::Result &board, Pool &pool) {
    State result(board);
    probability::Basic().analyze(result.basic, result.board);
    probability::Structure().analyze(result.structure, result.board, result.basic, pool.structure);
    return result;
}

void Position::rebuild(State &result, Pool &pool) {
    pool.clear();
    result.recountSafe();
    result.pending.clear();
    result.probabilityVersion = 0;
    probability::Basic().analyze(result.basic, result.board);
    probability::Structure().analyze(result.structure, result.board, result.basic, pool.structure);
}

Position::CheckedResult Position::analyzeChecked(const probability::ObservedBoard::Result &board, Pool &pool, probability::Probability::Pool &probabilityPool) {
    CheckedResult checked{board, CheckError::None, 0};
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
    if (!analyzeDistributions(result, distributions, distributionIds)) return checked;
    checked.totalWays = probability::Probability().countWays(distributionIds, result.board.totalMines - result.basic.mineSum, probabilityPool);

    // 分布全都非空却凑不出指定的总雷数时，才报总雷数冲突。
    if (checked.totalWays == 0.0L) {
        checked.error = CheckError::MineCountConflict;
        for (mss::size_t i = 0; i < result.structure.instanceIds.size; ++i) {
            if (distributions.list[distributionIds[i]].ways.count == 0) {
                checked.error = CheckError::ComponentConflict;
                break;
            }
        }
    }
    return checked;
}

probability::ObservedBoard::Delta Position::updateBoard(State &state, const probability::ObservedBoard::Delta::Change *changes, int count, probability::ObservedBoard::Pool &pool) {
    probability::ObservedBoard::Delta observed{pool.changes.push_back()};
    for (int i = 0; i < count; ++i) {
        const probability::ObservedBoard::Delta::Change &change = changes[i];
        state.remainingSafe_ += probability::ObservedBoard().isNumber(change.previous) - probability::ObservedBoard().isNumber(change.next);
        state.board.cells[0][change.cell] = change.next;
        pool.changes.push_back(observed.changes, change);
    }
    return observed;
}

void Position::update(State &result, const vector<probability::ObservedBoard::Delta::Change> &changes) {
    if (!changes.size) return;
    const probability::ObservedBoard::Delta observed = updateBoard(result, changes.data, changes.size, result.pending.board);
    probability::Basic().update(result.basic, result.board, observed, result.pending.basic);
    result.probabilityVersion = 0;
}

Position::ProbabilityResult Position::confirmMines(State &result, Pool &pool) {
    const ProbabilityResult probability = analyzeProbability(result, pool);
    if (Cancellation::Check().cancelled()) return {};
    using Cell = probability::ObservedBoard::CellState;
    Workspace &workspace = getWorkspace();
    vector<probability::ObservedBoard::Delta::Change> &changes = workspace.confirmations;
    changes.clear();
    mineCells(result, probability, pool.probabilities, [&](int cell) {
        changes.push_back({cell, Cell::Hidden, Cell::ForcedMine});
        result.confirmedMines.push_back(cell);
    });
    if (!changes.size) return probability;
    update(result, changes);
    return analyzeProbability(result, pool);
}

void Position::updateStructure(State &result, Pool &pool) {
    State::Pending &pending = result.pending;
    if (!pending.board.changes.data.size) return;
    const probability::ObservedBoard::Delta observed{{0, pending.board.changes.data.size}};
    const probability::Basic::Delta marks{{0, pending.basic.changes.data.size}};
    const probability::Structure::Delta delta = probability::Structure().update(result.structure, result.board, result.basic, pool.structure, pool.deltas.structure,
                                                                                observed, marks, pending.basic);
    pool.deltas.structure.added.pop_back(delta.added);
    pool.deltas.structure.removed.pop_back(delta.removed);
    pending.clear();
}

Position::Delta Position::updateWithDelta(State &result, const vector<probability::ObservedBoard::Delta::Change> &changes, Pool &pool) {
    return updateWithDelta(result, changes.data, changes.size, pool, pool.deltas);
}

Position::Delta Position::updateWithDelta(State &result, probability::ObservedBoard::Delta::Change change, Pool &pool) {
    return updateWithDelta(result, &change, 1, pool, pool.deltas);
}

Position::Delta Position::updateWithDelta(State &result, probability::ObservedBoard::Delta::Change change, Pool &pool, DeltaPool &deltas) {
    return updateWithDelta(result, &change, 1, pool, deltas);
}

Position::Delta Position::updateWithDelta(State &result, const probability::ObservedBoard::Delta::Change *changes, int count, Pool &pool, DeltaPool &deltas) {
    updateStructure(result, pool);
    const int previousSafe = result.remainingSafe_;
    const probability::ObservedBoard::Delta observed = updateBoard(result, changes, count, deltas.board);
    const probability::Basic::Delta basic = probability::Basic().update(result.basic, result.board, observed, deltas.basic);
    const probability::Structure::Delta structure = probability::Structure().update(result.structure, result.board, result.basic, pool.structure, deltas.structure, observed, basic, deltas.basic);
    Delta delta{observed, basic, structure};
    if (observed.changes.count != 0) {
        delta.safeChange = result.remainingSafe_ - previousSafe;
        delta.probabilityVersion = result.probabilityVersion;
        result.probabilityVersion = 0;
    }
    return delta;
}

void Position::applyDelta(State &result, const Delta &delta, const Pool &pool, bool reverse) {
    applyDelta(result, delta, pool.deltas, pool.structure, reverse);
}

void Position::applyDelta(State &result, const Delta &delta, const DeltaPool &deltas, const probability::Structure::Pool &structure, bool reverse) {
    if (reverse) {
        probability::Structure().applyDelta(result.structure, delta.structure, structure, deltas.structure, true);
        probability::Basic().applyDelta(result.basic, delta.basic, deltas.basic, true);
        probability::ObservedBoard().applyDelta(result.board, delta.board, deltas.board, true);
    } else {
        probability::ObservedBoard().applyDelta(result.board, delta.board, deltas.board);
        probability::Basic().applyDelta(result.basic, delta.basic, deltas.basic);
        probability::Structure().applyDelta(result.structure, delta.structure, structure, deltas.structure);
    }
    if (delta.board.changes.count != 0) {
        result.remainingSafe_ += reverse ? -delta.safeChange : delta.safeChange;
        result.probabilityVersion = reverse ? delta.probabilityVersion : 0;
    }
}

bool Position::analyzeDistributions(const State &result, probability::ShapeSolver::DistributionPool &pool, vector<probability::ShapeSolver::DistributionId> &distributionIds) {
    const probability::Structure::Result &structure = result.structure;
    const probability::Structure::Pool::Instances &instances = pool.shapes.instances;
    const probability::Basic::Result &basic = result.basic;
    distributionIds.resize(structure.instanceIds.size + (basic.unknownSum != 0));
    for (int i = 0; i < (int)structure.instanceIds.size; ++i) {
        const probability::Structure::Instance &instance = instances.list[structure.instanceIds[i]];
        distributionIds[i] = probability::ShapeSolver().analyze(instance, pool);
        if (distributionIds[i] < 0) return false;
    }
    if (basic.unknownSum != 0)
        distributionIds[structure.instanceIds.size] = probability::ShapeSolver().analyzeFreeCells(basic.unknownSum, pool);
    return true;
}

Position::ProbabilityResult Position::analyzeProbability(State &result, Pool &pool) {
    if (result.probabilityVersion == 0 || result.probabilityVersion != pool.probabilityVersion) {
        // 清池时旧切片已经失效。先废弃旧版本，成功后才让局面引用新版本。
        ++pool.probabilityVersion;
        pool.probabilities.clear();
        const ProbabilityResult next = analyzeProbability(result, pool, pool.probabilities);
        if (Cancellation::Check().cancelled()) return {};
        pool.cachedProbability = next;
        result.probabilityVersion = pool.probabilityVersion;
    }
    return pool.cachedProbability;
}

Position::ProbabilityResult Position::analyzeProbability(State &result, Pool &pool, probability::Probability::Pool &probabilities) {
    updateStructure(result, pool);
    Workspace &workspace = getWorkspace();
    vector<probability::ShapeSolver::DistributionId> &distributionIds = workspace.distributionIds;
    if (!analyzeDistributions(result, probabilities.distributions, distributionIds)) return {};
    const probability::Probability::Result probability = probability::Probability().analyze(distributionIds, result.board.totalMines - result.basic.mineSum, probabilities);
    const probability::Probability::BoxResult boxes = probability::Probability().projectBoxes(probability, distributionIds, result.structure, probabilities);
    probabilities.blockProbabilities.pop_back(probability.probabilities);
    probabilities.blocks.pop_back(probability.blocks);
    return {boxes, probability.totalWays};
}

long double Position::countWaysUncached(const State &result, Pool &pool) {
    Workspace &workspace = getWorkspace();
    vector<probability::ShapeSolver::DistributionId> &distributionIds = workspace.distributionIds;
    if (!analyzeDistributions(result, pool.distributions, distributionIds)) return 0;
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
    const probability::ObservedBoard::Delta observed = updateBoard(result, changes.data, changes.size, pool.deltas.board);
    const probability::Basic::Delta basic = probability::Basic().update(result.basic, result.board, observed, pool.deltas.basic);
    long double ways = 0.0L;
    if (validBasicDelta(result.board, result.basic, basic, pool.deltas.basic)) {
        const probability::Structure::Delta structure = probability::Structure().update(result.structure, result.board, result.basic, pool.structure, pool.deltas.structure, observed, basic, pool.deltas.basic);
        ways = countWaysUncached(result, pool);
        probability::Structure().applyDelta(result.structure, structure, pool.structure, pool.deltas.structure, true);
        pool.deltas.structure.added.pop_back(structure.added);
        pool.deltas.structure.removed.pop_back(structure.removed);
    }
    probability::Basic().applyDelta(result.basic, basic, pool.deltas.basic, true);
    probability::ObservedBoard().applyDelta(result.board, observed, pool.deltas.board, true);
    result.remainingSafe_ = previousSafe;
    pool.deltas.basic.changes.pop_back(basic.changes);
    pool.deltas.board.changes.pop_back(observed.changes);
    return ways;
}

void Position::observe(const State &position, const ProbabilityResult &probability, const probability::Probability::Pool &probabilities,
                       probability::ObservedBoard::CellId cell, probability::Observe::Result &result) {
    probability::Observe().observe(position.board, position.basic, position.structure, probability.boxes, probability.totalWays,
                      probabilities, cell, result);
}

Position::Enumeration &Position::prepareEnumeration(const State &state, const Pool &pool, const ProbabilityResult &probability) {
    Workspace &workspace = getWorkspace();
    Enumeration &data = workspace.enumeration;
    data.fixed.resize(0);
    data.fixed.resize(state.board.cells.rows() * state.board.cells.cols());
    probability.boxes.frontierCells(pool.probabilities, state.structure, [&](probability::ObservedBoard::CellId cell, long double mine) {
        if (mine == 1.0L) data.fixed.set(cell);
    });
    data.freeCells.clear();
    state.basic.tCells([&](probability::ObservedBoard::CellId cell) { data.freeCells.push_back(cell); });
    const vector<probability::Structure::InstanceId> &ids = state.structure.instanceIds;
    data.components.resize(ids.size);
    data.totals.clear();
    data.values.clear();
    int minimum = 0, maximum = data.freeCells.size;
    // 从后向前汇总剩余雷数范围，正向枚举时先排除不可能的总数，再展开具体格位。
    const Cancellation::Check check;
    for (int i = (int)ids.size - 1; i >= 0; --i) {
        Enumeration::Component &component = data.components[i];
        component = {data.values.size, data.totals.size, data.totals.size, minimum, maximum};
        const probability::Structure::Instance &instance = pool.structure.instances.list[ids[i]];
        int low = state.board.totalMines, high = 0;
        probability::ShapeSolver().forEachAssignment(instance, pool.structure, [&](const vector<char> &assignment, long double) {
            int total = 0;
            for (int box = 0; box < assignment.size; ++box) {
                total += assignment[box];
                data.values.push_back(assignment[box]);
            }
            data.totals.push_back(total);
            low = std::min(low, total);
            high = std::max(high, total);
        });
        if (!check.running()) return data;
        component.end = data.totals.size;
        minimum += low;
        maximum += high;
    }
    return data;
}

} // 命名空间 mss
