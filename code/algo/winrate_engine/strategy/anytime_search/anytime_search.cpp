#include "algo/winrate_engine/strategy/anytime_search/anytime_search.h"

#include <algorithm>

#include "algo/winrate_engine/long_term_risk/fifty_fifty/fifty_fifty.h"
#include "algo/winrate_engine/long_term_risk/long_term_risk.h"
#include "core/assert.h"
#include "core/compiler.h"

namespace mss::winrate {

AnytimeSearch::Pool::Pool()
    : deltaStart({}, {}, {}), firstLayerDepth(0), rootCount(0), resumeBranch(-1), secondWidth(0), deeperWidth(0), active(false) {}

void AnytimeSearch::Pool::clear(Position::Pool &positions) {
    layers.clear();
    if (active) positions.popDelta(deltaStart);
    active = false;
    moves.data.resize(0);
    branches.data.resize(0);
    rootRisk.resize(0);
    firstLayerDepth = 0;
    rootCount = 0;
    resumeBranch = -1;
}

struct AnytimeSearch::Workspace {
    Pool single;
    WinRateResult singleResult;
    FiftyFifty::Result fiftyFifty;
    Selection::Candidates candidates;
    Selection::Evaluation evaluation;
    LongTermRisk::Pool riskPool;
    Grid<long double> coarse, risk;
    vector<probability::ObservedBoard::CellId> selectedCells;
    vector<probability::ObservedBoard::Delta::Change> changes;
    vectorPool<int> order;
    vector<int> path;
};

MSS_NOINLINE AnytimeSearch::Workspace &AnytimeSearch::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

vectorPool<AnytimeSearch::Pool::Move>::vector AnytimeSearch::append(span<const Selection::Evaluation::Move> selected,
    const vectorPool<Selection::Evaluation::Outcome> &outcomes, int parent, int depth, Pool &pool, Pool::ProbabilityLayer &layer) {
    vectorPool<Pool::Move>::vector moves = pool.moves.push_back();
    for (const Selection::Evaluation::Move &evaluated : selected) {
        const int index = pool.moves.data.size;
        vectorPool<Pool::Branch>::vector branches = pool.branches.push_back();
        for (const Selection::Evaluation::Outcome &outcome : outcomes.span(evaluated.outcomes)) {
            const int probabilityIndex = layer.results.size;
            layer.results.push_back(outcome.probability);
            ++layer.pending;
            pool.branches.push_back(branches, {outcome.delta, outcome.chance, outcome.value, index, outcome.digit,
                                               outcome.knownSafe, depth, probabilityIndex, {0, 0}, false});
        }
        pool.moves.push_back(moves, {evaluated.value, evaluated.progressMultiplier, evaluated.cell, depth, parent, depth,
                                     branches, branches.count == 0});
    }
    return moves;
}

int AnytimeSearch::bestRoot(const Pool &pool) {
    if (pool.rootCount == 0) return -1;
    int best = 0;
    for (int i = 1; i < pool.rootCount; ++i) {
        const Pool::Move &move = pool.moves.data[i], &current = pool.moves.data[best];
        if (move.expandedDepth > current.expandedDepth ||
            (move.expandedDepth == current.expandedDepth && move.value + pool.rootRisk[i] > current.value + pool.rootRisk[best]))
            best = i;
    }
    return best;
}

void AnytimeSearch::record(const Pool &pool, int root, WinRateResult &result) {
    const Pool::Move &move = pool.moves.data[root];
    WinRateResult::Move &published = result.moves[root];
    published.value = move.value + pool.rootRisk[root];
    published.depth = move.expandedDepth;
    if (published.firstLayer == -1) {
        published.outcomes = result.outcomes.push_back();
        for (const Pool::Branch &branch : pool.branches.span(move.children))
            result.outcomes.push_back(published.outcomes, {branch.value, branch.digit});
    } else {
        for (int i = 0; i < (int)move.children.count; ++i)
            result.outcomes.data[published.outcomes.offset + i].value = pool.branches.data[move.children.offset + i].value;
    }
    const int layer = result.history.size;
    result.history.push_back({published.value, published.depth, -1});
    if (published.lastLayer != -1) result.history[published.lastLayer].next = layer;
    else published.firstLayer = layer;
    published.lastLayer = layer;
}

template <bool Publish>
void AnytimeSearch::buildRoot(Position::State &position, Position::Pool &positions, const Config &config,
                              span<const probability::ObservedBoard::CellId> requested, Pool &pool, WinRateResult &result) {
    using Cell = probability::ObservedBoard::CellState;
    using CellId = probability::ObservedBoard::CellId;
    using Kind = FiftyFifty::Result::Kind;
    Workspace &workspace = getWorkspace();
    FiftyFifty::Result &fiftyFifty = workspace.fiftyFifty;
    Selection::Candidates &candidates = workspace.candidates;
    Selection::Evaluation &evaluation = workspace.evaluation;
    LongTermRisk::Pool &riskPool = workspace.riskPool;
    Grid<long double> &coarse = workspace.coarse, &risk = workspace.risk;
    probability::Probability::Pool &probabilities = positions.probabilities;
    Position::ProbabilityResult probability = Position().analyzeProbability(position, positions);
    fiftyFifty.kind = Kind::None;
    fiftyFifty.cells.resize(0);
    if (requested.size == 0)
        FiftyFifty().detect(position, probability, probabilities, config.templatePrefix, fiftyFifty);

    const bool compensate = config.risk.hasValue() && fiftyFifty.kind == Kind::None;
    riskPool.clear();
    Selection select;
    span<const CellId> riskCells = requested;
    if (requested.size != 0) select.requested(position, positions, probability, requested, candidates);
    else {
        span<const long double> coarseScores;
        if (compensate) {
            LongTermRisk().coarse(position, positions, config.risk->coarsePrefix, riskPool, coarse);
            coarseScores = {coarse[0], coarse.rows() * coarse.cols()};
        }
        select.root(position, positions, probability, {fiftyFifty.cells.data, (int)fiftyFifty.cells.size}, coarseScores, candidates);
        if (compensate) {
            vector<CellId> &selected = workspace.selectedCells;
            selected.resize(candidates.cells.size);
            for (int i = 0; i < (int)selected.size; ++i) selected[i] = candidates.cells[i].cell;
            riskCells = {selected.data, (int)selected.size};
        }
    }
    result.nodes = candidates.nodes;
    if (candidates.cells.size == 0 || position.remainingSafe() == 0) return;
    if (compensate) {
        const LongTermRisk::Config riskConfig{config.templatePrefix, config.risk->eventLimit};
        LongTermRisk().score(position, positions, riskConfig, riskCells, riskPool, risk);
    }

    vector<probability::ObservedBoard::Delta::Change> &changes = workspace.changes;
    changes.resize(0);
    auto markMine = [&](CellId cell) { changes.push_back({cell, Cell::Hidden, Cell::ForcedMine}); };
    probability.boxes.frontierCells(probabilities, position.structure, [&](CellId cell, long double mine) {
        if (mine == 1.0L) markMine(cell);
    });
    if (probability.boxes.tCellProbability == 1.0L) position.basic.tCells(markMine);
    if (changes.size != 0) {
        Position().update(position, changes, positions);
        probability = Position().analyzeProbability(position, positions);
    }

    pool.deltaStart = {{positions.board.changes.push_back()}, {positions.basic.changes.push_back()},
                       {positions.structure.deltas.removed.push_back(), positions.structure.deltas.added.push_back()}};
    pool.active = true;
    pool.secondWidth = config.secondWidth;
    pool.deeperWidth = config.deeperWidth;
    Pool::ProbabilityLayer &initial = pool.layers.emplace_back(positions.distributions);
    select.evaluateRoot(position, positions, probability, candidates, initial.probabilities, evaluation);

    auto compensation = [&](CellId cell) { return compensate ? risk[0][cell] : 0.0L; };
    if (requested.size == 0 && evaluation.moves.size > 1) {
        const int keep = std::min((int)evaluation.moves.size, config.rootWidth);
        std::partial_sort(evaluation.moves.data, evaluation.moves.data + keep, evaluation.moves.data + evaluation.moves.size,
                          [&](const Selection::Evaluation::Move &left, const Selection::Evaluation::Move &right) {
            const long double a = left.value * left.progressMultiplier + compensation(left.cell);
            const long double b = right.value * right.progressMultiplier + compensation(right.cell);
            return a != b ? a > b : left.cell < right.cell;
        });
        evaluation.moves.resize(keep);
    }
    const vectorPool<Pool::Move>::vector roots = append({evaluation.moves.data, (int)evaluation.moves.size}, evaluation.outcomes,
                                                       -1, 0, pool, initial);
    pool.rootCount = roots.count;
    pool.rootRisk.resize(roots.count);
    bool finished = true;
    for (int i = 0; i < pool.rootCount; ++i) {
        const Pool::Move &move = pool.moves.data[i];
        pool.rootRisk[i] = move.finished ? 0.0L : compensation(move.cell);
        finished = finished && move.finished;
    }
    result.nodes += evaluation.nodes;
    result.engine = WinRateResult::Engine::Anytime;
    result.reason = fiftyFifty.kind == Kind::Forced ? WinRateResult::Reason::Forced :
                    fiftyFifty.kind == Kind::Semi ? WinRateResult::Reason::Semi : WinRateResult::Reason::ScoreWins;
    result.completion = finished ? WinRateResult::Completion::Finished : WinRateResult::Completion::Searching;
    if constexpr (Publish) {
        for (int i = 0; i < pool.rootCount; ++i) {
            const Pool::Move &move = pool.moves.data[i];
            result.moves.push_back({move.cell, move.value + pool.rootRisk[i], move.expandedDepth});
            record(pool, i, result);
        }
        result.recommendedFirst = bestRoot(pool);
        result.recommendedCount = 1;
    }
}

void AnytimeSearch::preparePosition(Position::State &position, Position::Pool &positions, int index, Pool &pool,
                                    Selection::Evaluation &evaluation, long long &budget) {
    const Pool::Branch &branch = pool.branches.data[index];
    const int depth = pool.moves.data[branch.parent].depth + 1;
    const int layerIndex = depth - pool.firstLayerDepth;
    Pool::ProbabilityLayer &parent = pool.layers[layerIndex - 1];
    const Position::ProbabilityResult probability = parent.results[branch.probabilityIndex];
    if ((int)pool.layers.size() == layerIndex) pool.layers.emplace_back(positions.distributions);
    Pool::ProbabilityLayer &layer = pool.layers[layerIndex];
    Selection().deep(position, positions, probability, parent.probabilities, layer.probabilities,
                     depth == 1 ? pool.secondWidth : pool.deeperWidth, evaluation);
    budget -= evaluation.nodes;
    const vectorPool<Pool::Move>::vector moves = append({evaluation.moves.data, (int)evaluation.moves.size},
                                                       evaluation.outcomes, index, depth, pool, layer);
    if (--parent.pending == 0) {
        parent.probabilities.clear();
        parent.results.resize(0);
    }
    Pool::Branch &prepared = pool.branches.data[index];
    prepared.children = moves;
    prepared.probabilityIndex = -1;
    prepared.expandedDepth = depth;
    prepared.value = 0.0L;
    prepared.finished = true;
    for (const Pool::Move &move : pool.moves.span(moves)) {
        prepared.value = std::max(prepared.value, move.value);
        prepared.finished = prepared.finished && move.finished;
    }
}

vectorPool<int>::vector AnytimeSearch::orderMoves(vectorPool<Pool::Move>::vector children, int depth, int resumeMove,
                                                  const Pool &pool, vectorPool<int> &order) {
    using Move = Pool::Move;
    vectorPool<int>::vector moves = order.push_back();
    if (resumeMove != -1) order.push_back(moves, resumeMove);
    for (int i = 0; i < (int)children.count; ++i) {
        const int index = (int)children.offset + i;
        const Move &move = pool.moves.data[index];
        if (index != resumeMove && !move.finished && move.expandedDepth < depth) order.push_back(moves, index);
    }
    const int first = resumeMove != -1 ? 1 : 0;
    if ((int)moves.count > first + 1) {
        auto priority = [&](int index) {
            const Move &move = pool.moves.data[index];
            return move.value * move.progressMultiplier + (move.parent == -1 ? pool.rootRisk[index] : 0.0L);
        };
        std::sort(order.data.data + moves.offset + first, order.data.data + moves.offset + moves.count, [&](int left, int right) {
            const long double a = priority(left), b = priority(right);
            return a != b ? a > b : left < right;
        });
    }
    return moves;
}

template <bool Publish>
void AnytimeSearch::expand(Position::State &position, Position::Pool &positions, long long nodeBudget,
                           Pool &pool, WinRateResult &result) {
    if (nodeBudget == 0 || result.completion != WinRateResult::Completion::Searching) return;
    Workspace &workspace = getWorkspace();
    Selection::Evaluation &evaluation = workspace.evaluation;
    vector<int> &path = workspace.path;
    vectorPool<int> &order = workspace.order;
    path.resize(0);
    for (int branch = pool.resumeBranch; branch != -1;) {
        const int move = pool.branches.data[branch].parent;
        path.push_back(branch);
        path.push_back(move);
        branch = pool.moves.data[move].parent;
    }

    long long budget = nodeBudget;
    // 返回暂停的分支下标，-1 表示当前子树已推进到本轮目标深度或终止。
    auto extendMove = [&]<typename ExtendPosition>(const ExtendPosition &extendPosition, int index, int depth,
                                                    span<const int> resume) -> int {
        const Pool::Move &move = pool.moves.data[index];
        const int moveDepth = move.depth;
        const vectorPool<Pool::Branch>::vector children = move.children;
        const int horizon = depth - moveDepth;
        const int resumeBranch = resume.size != 0 ? resume.data[--resume.size] : -1;
        const bool terminal = position.remainingSafe() <= 1 || position.board.totalMines == position.basic.mineSum;
        long double contributions[9]{};
        bool finished = true;
        for (int i = 0; i < (int)children.count; ++i) {
            const int branchIndex = (int)children.offset + i;
            Pool::Branch &branch = pool.branches.data[branchIndex];
            if (terminal) {
                if (branch.probabilityIndex != -1) {
                    Pool::ProbabilityLayer &layer = pool.layers[moveDepth - pool.firstLayerDepth];
                    if (--layer.pending == 0) {
                        layer.probabilities.clear();
                        layer.results.resize(0);
                    }
                    branch.probabilityIndex = -1;
                }
                branch.value = 1.0L;
                branch.finished = true;
            } else if (branch.knownSafe >= horizon + 2) {
                branch.value = 1.0L;
            } else if (branchIndex >= resumeBranch && !branch.finished && branch.expandedDepth < depth) {
                if (branch.probabilityIndex != -1 && budget <= 0) return branchIndex;
                const Position::Delta delta = branch.delta;
                Position().applyDelta(position, delta, positions);
                const int next = extendPosition(extendPosition, branchIndex, depth,
                                                branchIndex == resumeBranch ? resume : span<const int>());
                Position().applyDelta(position, delta, positions, true);
                if (next != -1) return next;
            }
            const Pool::Branch &expanded = pool.branches.data[branchIndex];
            contributions[expanded.digit] = expanded.probability * expanded.value;
            finished = finished && expanded.finished;
        }
        Pool::Move &expanded = pool.moves.data[index];
        expanded.value = 0.0L;
        for (long double contribution : contributions) expanded.value += contribution;
        expanded.finished = finished;
        expanded.expandedDepth = depth;
        return -1;
    };
    auto extendPosition = [&]<typename Extend>(const Extend &self, int index, int depth, span<const int> resume) -> int {
        if (pool.branches.data[index].probabilityIndex != -1)
            preparePosition(position, positions, index, pool, evaluation, budget);
        const Pool::Branch &branch = pool.branches.data[index];
        if (branch.finished || branch.expandedDepth >= depth) return -1;
        const vectorPool<Pool::Move>::vector children = branch.children;
        const int resumeMove = resume.size != 0 ? resume.data[--resume.size] : -1;
        const vectorPool<int>::vector moves = orderMoves(children, depth, resumeMove, pool, order);
        int next = -1;
        for (int i = 0; i < (int)moves.count; ++i) {
            const int move = order.data[moves.offset + i];
            next = extendMove(self, move, depth, move == resumeMove ? resume : span<const int>());
            if (next != -1) break;
        }
        order.pop_back(moves);
        if (next != -1) return next;
        Pool::Branch &expanded = pool.branches.data[index];
        expanded.value = 0.0L;
        expanded.finished = true;
        for (const Pool::Move &move : pool.moves.span(children)) {
            expanded.value = std::max(expanded.value, move.value);
            expanded.finished = expanded.finished && move.finished;
        }
        expanded.expandedDepth = depth;
        return -1;
    };

    int next = -1;
    vectorPool<Pool::Move>::vector roots;
    roots.offset = 0;
    roots.count = pool.rootCount;
    while (result.completion == WinRateResult::Completion::Searching) {
        const int depth = result.completedDepth + 1;
        span<const int> resume(path.data, (int)path.size);
        const int resumeMove = resume.size != 0 ? resume.data[--resume.size] : -1;
        if (resumeMove == -1) {
            for (int i = 0; i < pool.rootCount; ++i) {
                Pool::Move &move = pool.moves.data[i];
                if (!move.finished) continue;
                move.expandedDepth = depth;
                if constexpr (Publish) record(pool, i, result);
            }
        }
        const vectorPool<int>::vector moves = orderMoves(roots, depth, resumeMove, pool, order);
        for (int i = 0; i < (int)moves.count; ++i) {
            const int index = order.data[moves.offset + i];
            next = extendMove(extendPosition, index, depth, index == resumeMove ? resume : span<const int>());
            if (next != -1) break;
            if (pool.moves.data[index].finished) pool.rootRisk[index] = 0.0L;
            if constexpr (Publish) record(pool, index, result);
        }
        order.pop_back(moves);
        path.resize(0);
        while (!pool.layers.empty() && pool.layers.front().pending == 0) {
            pool.layers.pop_front();
            ++pool.firstLayerDepth;
        }
        if (next != -1) break;
        result.completedDepth = depth;
        bool finished = true;
        for (const Pool::Move &move : pool.moves.span(roots)) finished = finished && move.finished;
        if (finished) result.completion = WinRateResult::Completion::Finished;
    }
    pool.resumeBranch = next;
    result.nodes += nodeBudget - budget;
    if constexpr (Publish) result.recommendedFirst = bestRoot(pool);
}

void AnytimeSearch::start(Position::State &position, Position::Pool &positions, const Config &config,
                          span<const probability::ObservedBoard::CellId> requested, Pool &pool, WinRateResult &result) {
    buildRoot<true>(position, positions, config, requested, pool, result);
    if (result.completion == WinRateResult::Completion::Finished) pool.clear(positions);
}

void AnytimeSearch::advance(Position::State &position, Position::Pool &positions, long long nodeBudget, Pool &pool, WinRateResult &result) {
    expand<true>(position, positions, nodeBudget, pool, result);
    if (result.completion == WinRateResult::Completion::Finished) pool.clear(positions);
}

void AnytimeSearch::recommend(Position::State &position, Position::Pool &positions, const Config &config,
                              vector<probability::ObservedBoard::CellId> &recommendations) {
    assert_(config.recommendationBudget.hasValue(), "Anytime 单次推荐需要设置节点预算");
    Workspace &workspace = getWorkspace();
    Pool &pool = workspace.single;
    WinRateResult &result = workspace.singleResult;
    result.nodes = 0;
    result.completedDepth = 0;
    result.completion = WinRateResult::Completion::Finished;
    buildRoot<false>(position, positions, config, span<const probability::ObservedBoard::CellId>(), pool, result);
    expand<false>(position, positions, *config.recommendationBudget, pool, result);
    const int best = bestRoot(pool);
    if (best != -1) recommendations.push_back(pool.moves.data[best].cell);
    pool.clear(positions);
}

} // 命名空间 mss::winrate
