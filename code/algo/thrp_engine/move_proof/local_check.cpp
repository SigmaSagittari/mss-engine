#include "algo/thrp_engine/move_proof/local_check.h"

namespace mss::thrp {

template <int Words> struct LocalCheck::ChordProof {
    const Board::Geometry<Words> &geometry;
    Cells<Words> hidden, zeros, centers;

    struct Witness { Cells<Words> opens, chords; };

    Move chord(const Cells<Words> &unpaid, const Cells<Words> &mines,
               const Cells<Words> &shownNumbers, const std::uint8_t (&digits)[Words * 64]) const;
    bool witness(const Cells<Words> &targets, int target, Witness &found) const;
};

template <int Words>
Move LocalCheck::ChordProof<Words>::chord(const Cells<Words> &unpaid, const Cells<Words> &mines,
        const Cells<Words> &shownNumbers, const std::uint8_t (&digits)[Words * 64]) const {
    const vector<Cells<Words>> &adjacent = geometry.adjacent();
    for (Cells<Words> choices = shownNumbers; choices.any();) {
        const int cell = choices.firstSetBit();
        choices.reset(cell);
        const Cells<Words> nearbyMines = adjacent[cell] & mines;
        if (nearbyMines.popcount() != digits[cell]) continue;
        const Cells<Words> added = nearbyMines & unpaid;
        const int flagCost = added.popcount();
        if (flagCost > 1) continue;
        const Cells<Words> targets = adjacent[cell] & hidden;
        if ((targets & zeros).any() || targets.popcount() < 1 + flagCost) continue;

        Cells<Words> payingCenters;
        if (flagCost) {
            const Cells<Words> outside = geometry.neighborsOf(hidden & ~targets) & centers;
            // 还会用来跨出目标的旗不能抵掉双击中新付的旗费。
            payingCenters = geometry.neighborsOf(added | (unpaid & ~geometry.neighborsOf(outside)));
        }
        Witness witnesses[8];
        int count = 0;
        const Board::Neighbors &around = geometry.board.neighbors()[cell];
        for (int slot = 0, end = around.count; slot < end; ++slot) {
            const int target = around.cells[slot];
            if (!targets.test(target) || (adjacent[target] & zeros).any()) continue;
            Witness found;
            if (!witness(targets, target, found)) continue;
            if (!flagCost) return {Move::Kind::Chord, cell};
            for (int i = 0; i < count; ++i) {
                const Witness &prior = witnesses[i];
                if ((prior.opens & found.opens).any()) continue;
                if (!(prior.chords & found.chords & ~payingCenters).any())
                    return {Move::Kind::Chord, cell, geometry.neighborFlags(cell, added)};
            }
            witnesses[count++] = found;
        }
    }
    return {};
}

template <int Words>
bool LocalCheck::ChordProof<Words>::witness(const Cells<Words> &targets, int target, Witness &found) const {
    // 证人给出原策略为揭开 target 所付的一击。双击对外部的揭格须能在目标内重现。
    const vector<Cells<Words>> &adjacent = geometry.adjacent();
    found.opens.set(target);
    const Board::Neighbors &around = geometry.board.neighbors()[target];
    for (int i = 0, end = around.count; i < end; ++i) {
        const int center = around.cells[i];
        if (!centers.test(center)) continue;
        found.chords.set(center);
        const Cells<Words> outside = adjacent[center] & hidden & ~targets;
        if (!outside.any()) continue;
        if (!targets.test(center)) return false;
        found.opens.set(center);
        const Board::Neighbors &neighbors = geometry.board.neighbors()[center];
        for (int j = 0, neighborCount = neighbors.count; j < neighborCount; ++j) {
            const int other = neighbors.cells[j];
            if (!centers.test(other)) continue;
            Cells<Words> covered = adjacent[other];
            covered.set(other);
            if (!(outside & ~covered).any()) continue;
            if (zeros.test(other) || (adjacent[other] & hidden & ~targets).any()) return false;
            found.chords.set(other);
        }
    }
    return true;
}

template <int Words>
Move LocalCheck::prove(const Board::Geometry<Words> &geometry, const BoardState<Words> &boardState,
        const std::uint8_t (&digits)[Words * 64], const Cells<Words> &mines, const Cells<Words> &safe, const Cells<Words> &possibleZeros) {
    const Cells<Words> hidden = Cells<Words>(geometry.board.cells) & ~(boardState.revealed | mines);
    Cells<Words> zeros = possibleZeros & hidden, shownNumbers;
    mines.forEachSetBit([&](int cell) { zeros &= ~geometry.adjacent()[cell]; });
    boardState.revealed.forEachSetBit([&](int cell) {
        if (digits[cell]) shownNumbers.set(cell);
    });
    const Cells<Words> centers = hidden | shownNumbers;
    // 只有所有实旗均已证为雷时，补旗双击的交换论证才成立。
    if (!(boardState.flags & ~mines).any()) {
        const ChordProof<Words> proof{geometry, hidden, zeros, centers};
        const Move chord = proof.chord(mines & ~boardState.flags, mines, shownNumbers, digits);
        if (chord.kind != Move::Kind::None) return chord;
    }

    Cells<Words> openings = safe & hidden & ~boardState.flags & ~zeros;
    const vector<Cells<Words>> &adjacent = geometry.adjacent();
    while (openings.any()) {
        const int cell = openings.firstSetBit();
        openings.reset(cell);
        if ((adjacent[cell] & zeros).any()) continue;
        bool single = true;
        (adjacent[cell] & centers).forEachSetBit([&](int center) {
            single &= (adjacent[center] & hidden).popcount() <= 1;
        });
        if (single) return {Move::Kind::Open, cell};
    }
    return {};
}

template Move LocalCheck::prove<2>(const Board::Geometry<2> &, const BoardState<2> &, const std::uint8_t (&)[2 * 64],
    const Cells<2> &, const Cells<2> &, const Cells<2> &);
template Move LocalCheck::prove<4>(const Board::Geometry<4> &, const BoardState<4> &, const std::uint8_t (&)[4 * 64],
    const Cells<4> &, const Cells<4> &, const Cells<4> &);
template Move LocalCheck::prove<8>(const Board::Geometry<8> &, const BoardState<8> &, const std::uint8_t (&)[8 * 64],
    const Cells<8> &, const Cells<8> &, const Cells<8> &);

} // 命名空间 mss::thrp
