#include "algo/winrate_engine/strategy/anytime_search/selection/lite_eval.h"

namespace mss::winrate {

bool LiteEval::Bound::below(long double value, long double progress) const {
    return value * multiplier(progress) + compensation < floor;
}

bool LiteEval::belowBound(const Candidate::Move &candidate, const Bound &bound) {
    long double safety = 0.0L;
    for (int digit = 0; digit <= 8; ++digit) safety += candidate.observation.probability[digit];
    return bound.below(safety, candidate.observation.probability[9] == 0.0L ? 0.0L : safety);
}

bool LiteEval::evaluate(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                         const Candidate::Move &candidate, const Bound &bound, AnytimeTree *branches, Result &result) {
    using CellState = probability::ObservedBoard::CellState;
    using CellId = probability::ObservedBoard::CellId;
    const long double (&digitProbability)[10] = candidate.observation.probability;
    const long double mine = digitProbability[9];
    AnytimeTree::Move move(candidate.cell, result.nextSlot);
    if (mine == 1.0L) {
        move.slot = -1;
        move.finished = true;
        result.moves.push_back(move);
        return true;
    }

    // 未算的数字先按满分和有推进计算。每次按数字顺序求和，避免舍入误差改变同分排序。
    long double contributions[9], progressByDigit[9];
    const CellState previous = position.board.cells[0][candidate.cell];
    int order[9], count = 0;
    for (int digit = 0; digit <= 8; ++digit) {
        contributions[digit] = digitProbability[digit];
        progressByDigit[digit] = mine == 0.0L ? 0.0L : digitProbability[digit];
        if (digitProbability[digit] == 0.0L) continue;
        int i = count++;
        while (i > 0 && digitProbability[order[i - 1]] < digitProbability[digit]) {
            order[i] = order[i - 1];
            --i;
        }
        order[i] = digit;
    }
    if (terminal(position)) {
        for (int digit = 0; digit <= 8; ++digit) move.value += digitProbability[digit];
        if (bound.below(move.value, 0.0L)) return false;
        move.finished = true;
        move.terminalDigit = order[0];
        result.moves.push_back(move);
        return true;
    }

    AnytimeTree::Slot *slot = branches ? &branches->begin(move, positions.distributions) : nullptr;
    Position::DeltaPool &deltas = slot ? slot->deltas : positions.deltas;
    probability::Probability::Pool &children = slot ? slot->layer(move.generation).probabilities : positions.probabilities;
    const Cancellation::Check check;
    for (int i = 0; i < count; ++i) {
        const int digit = order[i];
        const Position::Delta delta = Position().updateWithDelta(position, {candidate.cell, previous, CellState(digit)}, positions, deltas);
        const Position::ProbabilityResult child = Position().analyzeProbability(position, positions, children);
        if (check.cancelled()) {
            Position().applyDelta(position, delta, deltas, positions.structure, true);
            deltas.pop(delta);
            if (branches) branches->discard(move);
            return false;
        }
        ++result.nodes;
        // 两个安全率须来自不同格。只有一个 T 格时，第二格只能从前沿选。
        const int freeCount = position.basic.unknownSum;
        long double best = freeCount > 0 ? 1.0L - child.boxes.tCellProbability : 0.0L;
        long double second = freeCount > 1 ? best : 0.0L;
        int known = 0;
        position.basic.safeCells([&](CellId) { ++known; });
        const int basicSafe = known;
        child.boxes.frontierCells(children, position.structure, [&](CellId, long double p) {
            known += p == 0.0L;
            const long double safety = 1.0L - p;
            if (safety > best) {
                second = best;
                best = safety;
            } else if (safety > second) second = safety;
        });
        const long double value = basicSafe > 1 ? 1.0L : basicSafe == 1 ? (4.0L + best) / 5.0L : (4.0L * best + second) / 5.0L;
        contributions[digit] = digitProbability[digit] * value;
        if (known <= candidate.linkedClears) progressByDigit[digit] = 0.0L;
        if (slot) {
            const int offEdgeClears = child.boxes.tCellProbability == 0.0L ? freeCount : 0;
            slot->retain(move, delta, child, child.totalWays / probability.totalWays, value, digit, known + offEdgeClears);
        }
        Position().applyDelta(position, delta, deltas, positions.structure, true);
        if (!slot) {
            child.release(children);
            deltas.pop(delta);
        }
        const bool complete = i + 1 == count;
        if (!complete && bound.floor <= bound.compensation) continue;
        long double scoreValue = 0.0L, progress = 0.0L;
        for (int d = 0; d <= 8; ++d) {
            scoreValue += contributions[d];
            progress += progressByDigit[d];
        }
        if (bound.below(scoreValue, progress)) {
            if (branches) branches->discard(move);
            return false;
        }
        if (complete) {
            move.value = scoreValue;
            move.progressMultiplier = bound.multiplier(progress);
        }
    }
    result.moves.push_back(move);
    return true;
}

// 将尾部新招插入已有的有序候选。同分时优先保留格号小的招。
void LiteEval::rank(Result &result, int width, const Grid<long double> &risk, AnytimeTree *branches) {
    vector<AnytimeTree::Move> &moves = result.moves;
    auto score = [&](const AnytimeTree::Move &move) {
        return move.value * move.progressMultiplier + (risk.rows() ? risk[0][move.cell] : 0.0L);
    };
    int i = moves.size - 1;
    const AnytimeTree::Move evaluated = moves[i];
    const long double value = score(evaluated);
    while (i > 0) {
        const AnytimeTree::Move &before = moves[i - 1];
        const long double previous = score(before);
        if (previous > value || (previous == value && before.cell < evaluated.cell)) break;
        moves[i--] = before;
    }
    moves[i] = evaluated;
    if (moves.size > width) {
        result.nextSlot = moves[width].slot;
        if (branches) branches->discard(moves[width]);
        moves.resize(width);
    } else result.nextSlot = moves.size;
}

} // 命名空间 mss::winrate
