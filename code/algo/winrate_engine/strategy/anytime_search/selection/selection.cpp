#include "algo/winrate_engine/strategy/anytime_search/selection/selection.h"

#include <algorithm>

#include "core/assert.h"
#include "core/compiler.h"

namespace mss::winrate {

struct Selection::Workspace {
    Candidate::List list;
    Candidate::Frontier deepFrontier;
    vector<probability::ObservedBoard::CellId> accepted;
};

MSS_NOINLINE Selection::Workspace &Selection::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

template <bool Root, typename Accept>
void Selection::filter(const Position::State &position, const Position::ProbabilityResult &probability,
                       const probability::Probability::Pool &probabilities, Candidate::List &list,
                       vector<probability::ObservedBoard::CellId> &accepted, bool detected, long long &nodes, Accept &&accept) {
    using CellId = probability::ObservedBoard::CellId;
    using Range = Candidate::Range;
    vector<Candidate::Cell> &cells = list.cells;
    accepted.clear();
    const int end = cells.size;
    int dead = end, rangeEnd = 0;
    long double floor = 0.0L;
    probability::Observe::Result deadObservation;
    for (int i = 0; i < end; ++i) {
        const Candidate::Cell &cell = cells[i];
        if (i == rangeEnd) {
            if (accepted.size >= 2) break;
            while (rangeEnd < end && cells[rangeEnd].range == cell.range) ++rangeEnd;
        }
        // 深层同档按雷率递增。已有两招且满分上界也落选时，后续格无需逐一求数字分布。
        if constexpr (!Root) {
            if (accepted.size >= 2 && LiteEval::Bound{floor, 0.0L}.below(1.0L - cell.mine, 1.0L)) break;
        }
        // 根只统计保留的招。深层已受支配的活格仍计入扩围门槛，并参与互换判定。
        if (cell.removed) {
            if constexpr (Root) continue;
            if (accepted.size >= 2) {
                accepted.push_back(cell.cell);
                continue;
            }
        }
        if (std::any_of(accepted.data, accepted.data + accepted.size, [&](CellId other) {
            return Candidate().interchangeable(position, probability, probabilities, cell.cell, other);
        })) continue;

        Candidate::Move candidate{cell.cell, {}, 0, false};
        const int index = list.observations.size ? list.observationIndex[cell.cell] : -1;
        if (index >= 0) candidate.observation = list.observations[index];
        else {
            Position().observe(position, probability, probabilities, cell.cell, candidate.observation);
            ++nodes;
        }
        if (!detected && cell.mine != 0.0L && Candidate().isDead(candidate.observation)) {
            if (!accepted.size && dead == end) {
                dead = i;
                deadObservation = candidate.observation;
            }
            continue;
        }
        accepted.push_back(cell.cell);
        const bool fallback = cell.range == Range::Fallback;
        if (!cell.removed) {
            // 仅第一招可支配后续档次，兜底档不做支配消去。
            const int stop = fallback ? i + 1 : accepted.size >= 2 ? rangeEnd : end;
            span<Candidate::Cell> later(cells.data + i + 1, stop - i - 1);
            if constexpr (Root) accept(candidate, later);
            else floor = accept(candidate, later);
        }
        if (fallback && (!Root || accepted.size >= 2)) break;
    }
    if (!accepted.size && dead != end) {
        Candidate::Move candidate{cells[dead].cell, deadObservation, 0, false};
        accept(candidate, {});
    } else if constexpr (!Root) {
        assert_(accepted.size != 0, "Anytime 未结束的子局面应有候选格");
    }
}

void Selection::root(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                     const vector<probability::ObservedBoard::CellId> &detected, int coarsePrefix, LongTermRisk::Pool &riskPool, Candidates &result) {
    Workspace &workspace = getWorkspace();
    Candidate::List &list = workspace.list;
    vector<probability::ObservedBoard::CellId> &accepted = workspace.accepted;
    result.cells.clear();
    result.nodes = 0;
    Candidate().collect(position, positions, probability, positions.probabilities, detected, coarsePrefix, &riskPool, result.frontier, list, result.nodes);
    filter<true>(position, probability, positions.probabilities, list, accepted, detected.size != 0, result.nodes,
                 [&](Candidate::Move &candidate, span<Candidate::Cell> later) {
        result.nodes += Candidate().condition(position, positions, result.frontier, candidate, later, false);
        result.cells.push_back(candidate);
    });
}

void Selection::requested(const Position::State &position, const Position::Pool &positions,
                          const Position::ProbabilityResult &probability, const vector<probability::ObservedBoard::CellId> &cells,
                          Candidates &result) {
    result.cells.clear();
    result.nodes = 0;
    bool needFrontier = false;
    for (int i = 0; i < (int)cells.size; ++i) {
        const probability::ObservedBoard::CellId cell = cells[i];
        probability::Observe::Result observation;
        if (position.basic.marks[0][cell] == probability::Basic::Mark::F) {
            observation.probability[9] = 1.0L;
        } else {
            Position().observe(position, probability, positions.probabilities, cell, observation);
            ++result.nodes;
            const long double mine = observation.probability[9];
            needFrontier |= mine != 0.0L && mine != 1.0L;
        }
        result.cells.push_back({cell, observation, 0, false});
    }
    if (needFrontier && !LiteEval().terminal(position)) result.frontier.load(position, probability, positions.probabilities, false);
    else {
        result.frontier.cells.clear();
        result.frontier.knownSafe = 0;
    }
}

void Selection::evaluate(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                         Candidate::Move &candidate, const Candidate::Frontier &frontier, span<Candidate::Cell> later,
                         AnytimeTree *branches, int width, const Grid<long double> &risk, LiteEval::Result &result) {
    LiteEval::Bound bound{0.0L, 0.0L};
    if (width && result.moves.size == width) {
        const AnytimeTree::Move &last = result.moves[width - 1];
        bound.floor = last.value * last.progressMultiplier;
        if (risk.rows()) {
            bound.floor += risk[0][last.cell];
            bound.compensation = risk[0][candidate.cell];
        }
        if (LiteEval().belowBound(candidate, bound)) return;
    }
    result.nodes += Candidate().condition(position, positions, frontier, candidate, later, !LiteEval().terminal(position));
    if (LiteEval().evaluate(position, positions, probability, candidate, bound, branches, result) && width)
        LiteEval().rank(result, width, risk, branches);
}

void Selection::evaluateRoot(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                             const Candidates &candidates, AnytimeTree *branches, int width, const Grid<long double> &risk, LiteEval::Result &result) {
    result.clear();
    for (int i = 0; i < candidates.cells.size; ++i) {
        Candidate::Move candidate = candidates.cells[i];
        evaluate(position, positions, probability, candidate, candidates.frontier, {}, branches, width, risk, result);
    }
}

void Selection::deep(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                     const probability::Probability::Pool &probabilities, AnytimeTree *branches, int width, LiteEval::Result &result) {
    Workspace &workspace = getWorkspace();
    Candidate::List &list = workspace.list;
    Candidate::Frontier &frontier = workspace.deepFrontier;
    vector<probability::ObservedBoard::CellId> &accepted = workspace.accepted;
    result.clear();
    Candidate().collect(position, positions, probability, probabilities, {}, 0, nullptr, frontier, list, result.nodes);
    filter<false>(position, probability, probabilities, list, accepted, false, result.nodes,
                  [&](Candidate::Move &candidate, span<Candidate::Cell> later) {
        evaluate(position, positions, probability, candidate, frontier, later, branches, width, {}, result);
        if (result.moves.size < width) return 0.0L;
        const AnytimeTree::Move &last = result.moves[width - 1];
        return last.value * last.progressMultiplier;
    });
}

} // 命名空间 mss::winrate
