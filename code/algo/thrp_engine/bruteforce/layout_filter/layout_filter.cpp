#include "algo/thrp_engine/bruteforce/layout_filter/layout_filter.h"

#include "algo/thrp_engine/dom/dom.h"
#include "algo/thrp_engine/bruteforce/layout_filter/constraints.h"
#include "algo/thrp_engine/bruteforce/layout_filter/joint_filter.h"

namespace mss {

template <int Words> void ThrPLayoutFilter<Words>::select(const ThrPGeometry<Words> &geometry, const ObservedBoard::Result &board, const Basic::Result &basic, const ThrPView<Words> &view, int spent, int minThrPPercent,
                             std::uint64_t memoryBytes, Result &result, ThrPObserver<ThrPFilterProgress> progress) {
    vector<ThrPLayout<Words>> &matches = result.layouts;
    matches.size = result.domCalls = result.nodes = 0;
    if (spent > 100 * (geometry.board.cells - geometry.board.mines) / minThrPPercent) return;

    const typename ThrPConstraints<Words>::Result constraints = ThrPConstraints<Words>().build(geometry, board, basic);
    if constexpr (Words == 2) {
        if (geometry.board.rows == 9 && geometry.board.cols == 9) {
            auto reportNodes = [&](std::uint64_t nodes) { progress({0, 0, 0, nodes}); };
            if (const std::size_t legal = ThrPJointFilter().select(geometry, constraints, view, spent, minThrPPercent, memoryBytes, matches, result.nodes, reportNodes)) {
                progress({legal, matches.size, 0, result.nodes});
                return;
            }
        }
    }

    std::size_t count = 0;
    auto visit = [&](const ThrPCells<Words> &mines) {
        ++count;
        const int bv = threeBV(geometry, mines);
        const int budget = 100 * bv / minThrPPercent - spent;
        if (budget >= 0) {
            const ThrPDom::Result minimum = ThrPDom().minimum(geometry, mines, view, budget);
            result.domCalls += minimum.searched;
            if (minimum.clicks != ThrPDom::overBudget) matches.push_back({mines, (std::uint16_t)bv, (std::uint16_t)minimum.clicks});
        }
        if ((count & 511) == 0) progress({count, matches.size, result.domCalls, result.nodes});
    };
    ThrPConstraints<Words>().forEach(constraints, visit);
    progress({count, matches.size, result.domCalls, result.nodes});
}

template <int Words> int ThrPLayoutFilter<Words>::threeBV(const ThrPGeometry<Words> &geometry, const ThrPCells<Words> &mines) {
    const int cells = geometry.board.cells;
    const ThrPCells<Words> *adjacent = geometry.adjacent;
    ThrPCells<Words> nearMines = mines;
    mines.forEachSetBit([&](int cell) { nearMines |= adjacent[cell]; });
    ThrPCells<Words> zeros = ThrPCells<Words>(cells) & ~nearMines;
    ThrPCells<Words> covered = mines | zeros;
    int count = 0;
    while (zeros.any()) {
        ++count;
        ThrPCells<Words> pending;
        pending.set(zeros.firstSetBit());
        do {
            zeros &= ~pending;
            ThrPCells<Words> connected;
            pending.forEachSetBit([&](int cell) { connected |= adjacent[cell]; });
            covered |= connected;
            pending = connected & zeros;
        } while (pending.any());
    }
    return count + cells - covered.popcount();
}

template struct ThrPLayoutFilter<2>;
template struct ThrPLayoutFilter<4>;
template struct ThrPLayoutFilter<8>;

} // 命名空间 mss
