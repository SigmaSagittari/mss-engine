#include "algo/thrp_engine/move_proof/move_proof.h"

namespace mss {

template <int Words> ThrPMove ThrPMoveProof::prove(const ThrPGeometry<Words> &geometry, const ThrPView<Words> &view, const std::uint8_t *digits, const Facts<Words> &facts) {
    const int cells = geometry.board.cells;
    const ThrPCells<Words> *adjacent = geometry.adjacent;
    const ThrPCells<Words> hidden = ThrPCells<Words>(cells) & ~(view.revealed | facts.mines);
    ThrPCells<Words> zeros = facts.possibleZeros & hidden;
    ThrPCells<Words> centers = hidden;
    for (int cell = 0; cell < cells; ++cell) {
        if (view.revealed.test(cell) && digits[cell] != 0) centers.set(cell);
        if ((adjacent[cell] & facts.mines).any()) zeros.reset(cell);
    }

    if (!(view.flags & ~facts.mines).any()) {
        const ThrPCells<Words> unpaidMines = facts.mines & ~view.flags;
        for (int cell = 0; cell < cells; ++cell) {
            if (!view.revealed.test(cell) || digits[cell] == 0) continue;
            const ThrPCells<Words> mines = adjacent[cell] & facts.mines;
            if (mines.popcount() != digits[cell]) continue;
            const ThrPCells<Words> added = mines & unpaidMines;
            if (added.popcount() > 1) continue;
            const ThrPCells<Words> targets = adjacent[cell] & hidden;
            if ((targets & zeros).any() || targets.popcount() < 1 + added.popcount()) continue;

            ThrPCells<Words> removableFlags = added;
            if (added.any()) {
                unpaidMines.forEachSetBit([&](int mine) {
                    bool onlyInside = true;
                    (adjacent[mine] & centers).forEachSetBit([&](int center) {
                        if ((adjacent[center] & hidden & ~targets).any()) onlyInside = false;
                    });
                    if (onlyInside) removableFlags.set(mine);
                });
            }
            // 每个证人必须保证原策略为揭开它支付的一击可省。
            struct Witness { ThrPCells<Words> opens, chords; };
            Witness witnesses[8];
            int count = 0;
            bool proved = false;
            targets.forEachSetBit([&](int target) {
                if (proved || (adjacent[target] & zeros).any()) return;
                Witness found;
                found.opens.set(target);
                bool valid = true;
                (adjacent[target] & centers).forEachSetBit([&](int center) {
                    if (!valid) return;
                    found.chords.set(center);
                    const ThrPCells<Words> outside = adjacent[center] & hidden & ~targets;
                    if (!outside.any()) return;
                    if (!targets.test(center)) {
                        valid = false;
                        return;
                    }
                    found.opens.set(center);
                    (adjacent[center] & centers).forEachSetBit([&](int other) {
                        ThrPCells<Words> covered = adjacent[other];
                        covered.set(other);
                        if (!(outside & ~covered).any()) return;
                        if (zeros.test(other) || (adjacent[other] & hidden & ~targets).any()) valid = false;
                        else found.chords.set(other);
                    });
                });
                if (!valid) return;
                if (!added.any()) {
                    proved = true;
                    return;
                }
                for (int i = 0; i < count; ++i) {
                    const Witness &prior = witnesses[i];
                    if ((prior.opens & found.opens).any()) continue;
                    bool shareFlag = true;
                    (prior.chords & found.chords).forEachSetBit([&](int chord) {
                        if (!(adjacent[chord] & removableFlags).any()) shareFlag = false;
                    });
                    if (shareFlag) proved = true;
                }
                witnesses[count++] = found;
            });
            if (proved) return {ThrPMove::Kind::Chord, cell, geometry.neighborFlags(cell, added)};
        }
    }

    const ThrPCells<Words> safe = facts.safe & hidden & ~view.flags & ~zeros;
    for (int cell = 0; cell < cells; ++cell) {
        if (!safe.test(cell) || (adjacent[cell] & zeros).any()) continue;
        bool single = true;
        (adjacent[cell] & centers).forEachSetBit([&](int center) {
            if ((adjacent[center] & hidden).popcount() > 1) single = false;
        });
        if (single) return {ThrPMove::Kind::Open, cell};
    }
    return {};
}

template ThrPMove ThrPMoveProof::prove<2>(const ThrPGeometry<2> &, const ThrPView<2> &, const std::uint8_t *, const Facts<2> &);

template ThrPMove ThrPMoveProof::prove<4>(const ThrPGeometry<4> &, const ThrPView<4> &, const std::uint8_t *, const Facts<4> &);

template ThrPMove ThrPMoveProof::prove<8>(const ThrPGeometry<8> &, const ThrPView<8> &, const std::uint8_t *, const Facts<8> &);

} // 命名空间 mss
