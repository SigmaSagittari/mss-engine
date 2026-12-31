#include "algo/winrate_engine/strategy/anytime_search/anytime_search.h"

#include <algorithm>
#include <limits>

#include "algo/winrate_engine/long_term_risk/fifty_fifty/fifty_fifty.h"
#include "algo/winrate_engine/long_term_risk/long_term_risk.h"
#include "core/assert.h"
#include "core/compiler.h"

namespace mss::winrate {

void AnytimeSearch::Config::hash(U128Hasher &hasher) const {
    hasher.mix(rootWidth, secondWidth, deeperWidth, templatePrefix, risk.hasValue(), recommendationBudget.hasValue());
    if (risk.hasValue()) hasher.mix(risk->coarsePrefix, risk->eventLimit);
    if (recommendationBudget.hasValue()) hasher.mix(*recommendationBudget);
}

void AnytimeSearch::Pool::clear() {
    tree.clear();
    roots = {};
    resume.clear();
    rootRisk.clear();
    completedDepth = targetDepth = nextDepth = 0;
    nodes = 0;
}

struct AnytimeSearch::Workspace {
    Pool single;
    FiftyFifty::Result fiftyFifty;
    Selection::Candidates candidates;
    LiteEval::Result evaluation;
    LongTermRisk::Pool riskPool;
    Grid<long double> risk;
    vector<probability::ObservedBoard::CellId> selectedCells;
    vectorPool<int> order;
};

MSS_NOINLINE AnytimeSearch::Workspace &AnytimeSearch::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

int AnytimeSearch::bestRoot(const vector<AnytimeTree::Move> &moves, int count, const vector<long double> &risk) {
    // 已求完的分数在任意深度都有效，历史只记录实际完成的层。
    int deepest = 0;
    for (int i = 0; i < count; ++i) deepest = std::max(deepest, moves[i].expandedDepth);
    int best = -1;
    for (int i = 0; i < count; ++i) {
        const AnytimeTree::Move &move = moves[i];
        if (move.slot < 0 || (!move.finished && move.expandedDepth < deepest)) continue;
        if (best < 0 || move.value + risk[i] > moves[best].value + risk[best]) best = i;
    }
    return best;
}

void AnytimeSearch::record(const Pool &pool, int root, Result &result) {
    const AnytimeTree::Move &move = pool.tree.moves.data[root];
    Result::Move &published = result.moves[root];
    published.value = move.value + pool.rootRisk[root];
    published.depth = move.expandedDepth;
    if (published.firstLayer == -1) {
        published.outcomes = result.outcomes.push_back();
        if (move.terminalDigit >= 0) result.outcomes.push_back(published.outcomes, {1.0L, move.terminalDigit});
        if (move.outcomes.count)
            for (const AnytimeTree::Branch &branch : pool.tree.slots[move.slot].branches.span(move.outcomes))
                result.outcomes.push_back(published.outcomes, {branch.value, branch.digit});
    } else {
        const vector<AnytimeTree::Branch> &branches = pool.tree.slots[move.slot].branches.data;
        for (int i = 0; i < move.outcomes.count; ++i)
            result.outcomes.data[published.outcomes.offset + i].value = branches[move.outcomes.offset + i].value;
    }
    const int layer = result.history.size;
    result.history.push_back({published.value, published.depth, -1});
    if (published.lastLayer != -1) result.history[published.lastLayer].next = layer;
    else published.firstLayer = layer;
    published.lastLayer = layer;
}

int AnytimeSearch::buildRoot(Position::State &position, Position::Pool &positions, const Config &config,
                             const vector<probability::ObservedBoard::CellId> &requested, Pool &pool, Result *result, bool keep) {
    using CellId = probability::ObservedBoard::CellId;
    using Kind = FiftyFifty::Result::Kind;
    Workspace &workspace = getWorkspace();
    FiftyFifty::Result &fiftyFifty = workspace.fiftyFifty;
    Selection::Candidates &candidates = workspace.candidates;
    LiteEval::Result &evaluation = workspace.evaluation;
    LongTermRisk::Pool &riskPool = workspace.riskPool;
    Grid<long double> &risk = workspace.risk;
    const Position::ProbabilityResult probability = Position().analyzeProbability(position, positions);
    const Cancellation::Check check;
    if (check.cancelled()) return -1;
    riskPool.clear();
    Kind kind = Kind::None;
    if (!requested.size) {
        const vector<long double> &mines = riskPool.mineProbabilities(position, probability, positions.probabilities);
        FiftyFifty().detect(position, mines, config.templatePrefix, fiftyFifty);
        kind = fiftyFifty.kind;
    }
    const bool compensate = config.risk.hasValue() && kind == Kind::None;
    Selection select;
    if (requested.size) select.requested(position, positions, probability, requested, candidates);
    else select.root(position, positions, probability, fiftyFifty.cells, compensate ? config.risk->coarsePrefix : 0, riskPool, candidates);
    if (check.cancelled()) return -1;
    pool.nodes = candidates.nodes;
    if (!candidates.cells.size || (!requested.size && !position.remainingSafe())) {
        if (result) result->nodes = pool.nodes;
        return -1;
    }
    if (compensate) {
        vector<CellId> &selected = workspace.selectedCells;
        selected.clear();
        for (int i = 0; i < candidates.cells.size; ++i)
            if (candidates.cells[i].observation.probability[9] != 1.0L) selected.push_back(candidates.cells[i].cell);
        LongTermRisk().score(position, positions, {config.templatePrefix, config.risk->eventLimit}, selected, riskPool, risk);
        if (check.cancelled()) return -1;
    } else risk.resize(0, 0, 0.0L);

    select.evaluateRoot(position, positions, probability, candidates, keep ? &pool.tree : nullptr,
                        requested.size ? 0 : config.rootWidth, risk, evaluation);
    if (check.cancelled()) return -1;
    const vector<AnytimeTree::Move> &moves = evaluation.moves;
    pool.nodes += evaluation.nodes;
    pool.rootRisk.resize(moves.size);
    for (int i = 0; i < moves.size; ++i) {
        pool.rootRisk[i] = moves[i].finished || !compensate ? 0.0L : risk[0][moves[i].cell];
        if (!moves[i].finished) pool.targetDepth = 1;
    }
    if (!keep) {
        const int best = bestRoot(moves, moves.size, pool.rootRisk);
        return best < 0 ? -1 : moves[best].cell;
    }
    pool.secondWidth = config.secondWidth;
    pool.deeperWidth = config.deeperWidth;
    pool.roots = pool.tree.append(moves, 0);
    if (result) {
        result->nodes = pool.nodes;
        result->reason = kind == Kind::Forced ? Result::Reason::Forced :
                         kind == Kind::Semi ? Result::Reason::Semi : Result::Reason::ScoreWins;
        result->completion = pool.searching() ? Result::Completion::Searching : Result::Completion::Finished;
        for (int i = 0; i < moves.size; ++i) {
            result->moves.push_back({moves[i].cell, 0.0L, 0});
            record(pool, i, *result);
        }
        result->recommended = bestRoot(moves, moves.size, pool.rootRisk);
    }
    return -1;
}

void AnytimeSearch::preparePosition(Position::State &position, Position::Pool &positions, int index, int outcome, int level,
                                    Pool &pool, LiteEval::Result &evaluation, long long &budget) {
    // 子招及各数字的增量共用树槽。完整写入一个节点后才能在下一分支暂停。
    Cancellation::Pause pause;
    AnytimeTree &tree = pool.tree;
    const AnytimeTree::Move &move = tree.moves.data[index];
    AnytimeTree::Slot &slot = tree.slots[move.slot];
    const int branchIndex = move.outcomes.offset + outcome;
    // 延后多轮才展开的分支只依赖增量。旧层已回收时补算一次，按实际分析次数扣费。
    const bool expired = tree.generation - move.generation > 1;
    AnytimeTree::Layer &layer = slot.layer(move.generation);
    probability::Probability::Pool &probabilities = expired ? positions.probabilities : layer.probabilities;
    const Position::ProbabilityResult probability = expired ? Position().analyzeProbability(position, positions, probabilities)
                                                            : layer.results[move.firstProbability + outcome];
    Selection().deep(position, positions, probability, probabilities, &tree, level == 1 ? pool.secondWidth : pool.deeperWidth, evaluation);
    if (expired) probability.release(probabilities);
    budget -= evaluation.nodes + expired;
    AnytimeTree::Branch &branch = slot.branches.data[branchIndex];
    branch.children = tree.append(evaluation.moves, level);
}

vectorPool<int>::vector AnytimeSearch::orderMoves(vectorPool<AnytimeTree::Move>::vector children, int level,
                                                  const Pool &pool, vectorPool<int> &order) {
    const int resume = level < pool.resume.size ? pool.resume[level].move : -1;
    vectorPool<int>::vector moves = order.push_back();
    if (resume >= 0) order.push_back(moves, resume);
    for (int i = 0; i < children.count; ++i) {
        const int index = children.offset + i;
        const AnytimeTree::Move &move = pool.tree.moves.data[index];
        if (index != resume && !move.finished && move.expandedDepth < pool.targetDepth) order.push_back(moves, index);
    }
    const int first = resume >= 0 ? 1 : 0;
    if (moves.count > first + 1) {
        auto priority = [&](int index) {
            const AnytimeTree::Move &move = pool.tree.moves.data[index];
            return move.value * move.progressMultiplier + (level == 0 ? pool.rootRisk[index] : 0.0L);
        };
        std::sort(order.data.data + moves.offset + first, order.data.data + moves.offset + moves.count, [&](int left, int right) {
            const long double a = priority(left), b = priority(right);
            return a != b ? a > b : left < right;
        });
    }
    return moves;
}

void AnytimeSearch::expand(Position::State &position, Position::Pool &positions, long long nodeBudget, Pool &pool, Result *result) {
    if (!nodeBudget || !pool.searching()) return;
    Workspace &workspace = getWorkspace();
    LiteEval::Result &evaluation = workspace.evaluation;
    vectorPool<int> &order = workspace.order;
    AnytimeTree &tree = pool.tree;
    long long budget = nodeBudget;
    constexpr int finished = std::numeric_limits<int>::max();

    // 同一次遍历用于根招和子招。暂停时逐层留下未完成的招法及数字下标。
    Cancellation::Check().dispatch([&]<bool Cancellable>(Cancellation *task) {
        auto visit = [&]<typename Visit>(const Visit &self, vectorPool<AnytimeTree::Move>::vector children, int level) -> bool {
            const int depth = pool.targetDepth;
            const vectorPool<int>::vector moves = orderMoves(children, level, pool, order);
            for (int i = 0; i < moves.count; ++i) {
                const int index = order.data[moves.offset + i];
                const AnytimeTree::Move &move = tree.moves.data[index];
                const vectorPool<AnytimeTree::Branch>::vector outcomes = move.outcomes;
                AnytimeTree::Slot &slot = tree.slots[move.slot];
                const int first = level < pool.resume.size ? pool.resume[level].outcome : 0;
                long double contributions[9]{};
                bool complete = true;
                for (int j = 0; j < outcomes.count; ++j) {
                    const int id = outcomes.offset + j;
                    AnytimeTree::Branch &branch = slot.branches.data[id];
                    if (j >= first && !branch.finished) {
                        const int due = level + branch.knownSafe - 1;
                        if (depth < due) {
                            branch.value = 1.0L;
                            pool.nextDepth = std::min(pool.nextDepth, due);
                        } else {
                            const bool unexpanded = !branch.children.count;
                            bool pause = budget <= 0;
                            if constexpr (Cancellable)
                                if (unexpanded && !pause) pause = !task->running();
                            if (unexpanded && pause) {
                                pool.resume.resize(level + 1);
                                pool.resume[level] = {index, j};
                                order.pop_back(moves);
                                return false;
                            }
                            // 追加子招可扩容本槽，跨递归只保留切片与下标。
                            const Position::Delta delta = branch.delta;
                            Position().applyDelta(position, delta, slot.deltas, positions.structure);
                            if (unexpanded) {
                                pool.resume.clear();
                                preparePosition(position, positions, index, j, level + 1, pool, evaluation, budget);
                            }
                            const vectorPool<AnytimeTree::Move>::vector next = slot.branches.data[id].children;
                            const bool descend = level + 1 < depth;
                            const bool advanced = !descend || self(self, next, level + 1);
                            Position().applyDelta(position, delta, slot.deltas, positions.structure, true);
                            if (!advanced) {
                                pool.resume[level] = {index, j};
                                order.pop_back(moves);
                                return false;
                            }
                            AnytimeTree::Branch &expanded = slot.branches.data[id];
                            expanded.value = 0.0L;
                            expanded.finished = true;
                            for (const AnytimeTree::Move &child : tree.moves.span(next)) {
                                expanded.value = std::max(expanded.value, child.value);
                                expanded.finished = expanded.finished && child.finished;
                            }
                            if (!descend && !expanded.finished) pool.nextDepth = std::min(pool.nextDepth, depth + 1);
                        }
                    }
                    const AnytimeTree::Branch &expanded = slot.branches.data[id];
                    contributions[expanded.digit] = expanded.chance * expanded.value;
                    complete = complete && expanded.finished;
                }
                AnytimeTree::Move &expanded = tree.moves.data[index];
                expanded.value = 0.0L;
                for (long double contribution : contributions) expanded.value += contribution;
                expanded.finished = complete;
                expanded.expandedDepth = depth;
                if (!level) {
                    if (complete) pool.rootRisk[index] = 0.0L;
                    if (result) record(pool, index, *result);
                }
            }
            order.pop_back(moves);
            return true;
        };

        while (pool.searching()) {
            if (!pool.resume.size) {
                tree.nextLayer();
                pool.nextDepth = finished;
            }
            if (!visit(visit, pool.roots, 0)) break;
            pool.completedDepth = pool.targetDepth;
            // 只余延后分支时直接跳至最近一次需要展开的深度。
            pool.targetDepth = pool.nextDepth == finished ? 0 : pool.nextDepth;
        }
        pool.nodes += nodeBudget - budget;
        if (result) {
            result->completedDepth = pool.completedDepth;
            result->nodes = pool.nodes;
            result->completion = pool.searching() ? Result::Completion::Searching : Result::Completion::Finished;
            result->recommended = bestRoot(tree.moves.data, pool.roots.count, pool.rootRisk);
        }
    });
}

void AnytimeSearch::start(Position::State &position, Position::Pool &positions, const Config &config,
                          const vector<probability::ObservedBoard::CellId> &requested, Pool &pool, Result &result) {
    pool.clear();
    result = Result();
    buildRoot(position, positions, config, requested, pool, &result, true);
    if (!pool.searching()) pool.clear();
}

void AnytimeSearch::advance(Position::State &position, Position::Pool &positions, long long nodeBudget, Pool &pool, Result &result) {
    expand(position, positions, nodeBudget, pool, &result);
    if (!pool.searching()) pool.clear();
}

void AnytimeSearch::recommend(Position::State &position, Position::Pool &positions, const Config &config,
                              vector<probability::ObservedBoard::CellId> &recommendations) {
    assert_(config.recommendationBudget.hasValue(), "Anytime 单次推荐需要设置节点预算");
    Workspace &workspace = getWorkspace();
    Pool &pool = workspace.single;
    recommendations.clear();
    const long long budget = *config.recommendationBudget;
    int cell = buildRoot(position, positions, config, {}, pool, nullptr, budget != 0);
    if (budget) {
        expand(position, positions, budget, pool, nullptr);
        const int best = bestRoot(pool.tree.moves.data, pool.roots.count, pool.rootRisk);
        if (best >= 0) cell = pool.tree.moves.data[best].cell;
    }
    if (cell >= 0) recommendations.push_back(cell);
    pool.clear();
}

} // 命名空间 mss::winrate
