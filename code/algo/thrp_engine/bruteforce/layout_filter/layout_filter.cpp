#include "algo/thrp_engine/bruteforce/layout_filter/layout_filter.h"

#include "algo/thrp_engine/dom/dom.h"
#include "algo/thrp_engine/bruteforce/layout_filter/constraints.h"
#include "algo/thrp_engine/bruteforce/layout_filter/joint_filter.h"

namespace mss {

void ThrPLayoutFilter::select(const ObservedBoard::Result &board, const Basic::Result &basic, const ThrPView &view, int spent, int minThrPPercent,
                             std::uint64_t memoryBytes, Result &result, ThrPObserver<Progress> progress) {
    vector<ThrPLayout> &matches = result.layouts;
    matches.size = result.domCalls = result.nodes = 0;
    if (spent > 100 * (ThrPBoard::cells - ThrPBoard::mines) / minThrPPercent) return;

    const ThrPConstraints::Result constraints = ThrPConstraints().build(board, basic);
    if constexpr (ThrPBoard::side == 9) {
        auto reportNodes = [&](std::uint64_t nodes) { progress({0, 0, 0, nodes}); };
        if (const std::size_t legal = ThrPJointFilter().select(constraints, view, spent, minThrPPercent, memoryBytes, matches, result.nodes, reportNodes)) {
            progress({legal, matches.size, 0, result.nodes});
            return;
        }
    }

    std::size_t count = 0;
    auto visit = [&](const ThrPCells &mines) {
        ++count;
        const int bv = threeBV(mines);
        const int budget = 100 * bv / minThrPPercent - spent;
        if (budget >= 0) {
            const ThrPDom::Result minimum = ThrPDom().minimum(mines, view, budget);
            result.domCalls += minimum.searched;
            if (minimum.clicks != ThrPDom::overBudget) matches.push_back({mines, (std::uint8_t)bv, (std::uint8_t)minimum.clicks});
        }
        if ((count & 511) == 0) progress({count, matches.size, result.domCalls, result.nodes});
    };
    ThrPConstraints().forEach(constraints, visit);
    progress({count, matches.size, result.domCalls, result.nodes});
}

int ThrPLayoutFilter::threeBV(const ThrPCells &mines) {
    constexpr int cells = ThrPBoard::cells;
    const ThrPCells *adjacent = ThrPBoard().neighbors();
    ThrPCells nearMines = mines;
    mines.forEachSetBit([&](int cell) { nearMines |= adjacent[cell]; });
    ThrPCells zeros = ThrPCells(cells) & ~nearMines;
    ThrPCells covered = mines | zeros;
    int count = 0;
    while (zeros.any()) {
        ++count;
        ThrPCells pending;
        pending.set(zeros.firstSetBit());
        do {
            zeros &= ~pending;
            ThrPCells connected;
            pending.forEachSetBit([&](int cell) { connected |= adjacent[cell]; });
            covered |= connected;
            pending = connected & zeros;
        } while (pending.any());
    }
    return count + cells - covered.popcount();
}

} // 命名空间 mss
