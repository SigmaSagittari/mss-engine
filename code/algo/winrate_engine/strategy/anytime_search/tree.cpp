#include "algo/winrate_engine/strategy/anytime_search/tree.h"

namespace mss::winrate {

void AnytimeTree::clear() {
    slots.clear();
    moves.data.clear();
    generation = 0;
}

void AnytimeTree::nextLayer() {
    ++generation;
    for (Slot &slot : slots) slot.layer(generation).clear();
}

AnytimeTree::Slot &AnytimeTree::begin(Move &move, probability::ShapeSolver::DistributionPool &distributions) {
    if (move.slot == (int)slots.size()) slots.emplace_back(distributions);
    Slot &slot = slots[move.slot];
    move.outcomes = slot.branches.push_back();
    move.generation = generation;
    move.firstProbability = slot.layer(generation).results.size;
    return slot;
}

void AnytimeTree::discard(const Move &move) {
    if (!move.outcomes.count) return;
    Slot &slot = slots[move.slot];
    if (!move.finished) {
        Layer &layer = slot.layer(move.generation);
        slot.deltas.pop(slot.branches.data[move.outcomes.offset].delta);
        layer.results[move.firstProbability].release(layer.probabilities);
        layer.results.resize(move.firstProbability);
    }
    slot.branches.pop_back(move.outcomes);
}

vectorPool<AnytimeTree::Move>::vector AnytimeTree::append(const vector<Move> &selected, int depth) {
    vectorPool<Move>::vector children = moves.push_back();
    for (int i = 0; i < selected.size; ++i) {
        Move move = selected[i];
        move.expandedDepth = depth;
        moves.push_back(children, move);
    }
    return children;
}

} // 命名空间 mss::winrate
