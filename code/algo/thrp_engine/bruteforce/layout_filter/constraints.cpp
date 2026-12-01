#include "algo/thrp_engine/bruteforce/layout_filter/constraints.h"
#include "core/compiler.h"

#include <algorithm>

namespace mss {

template <int Words> struct ThrPConstraints::Workspace {
    struct Ranked {
        ThrPCells<Words> order;
        ThrPLayout<Words> layout;
    };
    struct Enumeration {
        struct Variable { int count; std::uint16_t equations[8]; };

        // 危险：省去整盘清零。forEach 填入 vars 的格数前缀及各自的方程编号前缀，
        // demand 和 left 也只填方程数前缀，内层递归复用同一份。
        Variable vars[Words * 64];
        int demand[Words * 64], left[Words * 64];
    } enumeration;

    // 危险：省去清零，sort 只填入并读取 constraints.cells 中格号的位序。
    int bit[Words * 64];
    vector<Ranked> sorted;
};

template <int Words> MSS_NOINLINE ThrPConstraints::Workspace<Words> &ThrPConstraints::getWorkspace() {
    static thread_local Workspace<Words> workspace;
    return workspace;
}

template <int Words> ThrPConstraints::Result<Words> ThrPConstraints::build(const ThrPGeometry<Words> &geometry, const ObservedBoard::Result &board, const Basic::Result &basic) {
    const int n = geometry.board.cells, cols = geometry.board.cols;
    Result<Words> result;
    result.digits.resize(n);
    int degree[Words * 64]{};
    for (int cell = 0; cell < n; ++cell) {
        const Basic::Mark mark = basic.marks[cell / cols][cell % cols];
        if (mark == Basic::Mark::F) result.fixedMines.set(cell);
        if (mark == Basic::Mark::H || mark == Basic::Mark::T) {
            result.unknown.set(cell);
            result.cells.push_back(cell);
        }
    }
    result.remainingMines = board.totalMines - basic.mineSum;
    const ThrPCells<Words> *adjacent = geometry.adjacent;
    for (int cell = 0; cell < n; ++cell) {
        const ObservedBoard::CellState state = board.cells[cell / cols][cell % cols];
        result.digits[cell] = ObservedBoard().isNumber(state) ? ObservedBoard().numberValue(state) : 9;
        if (!ObservedBoard().isNumber(state)) continue;
        const ThrPCells<Words> unknown = adjacent[cell] & result.unknown;
        if (!unknown.any()) continue;
        result.equations.push_back({unknown, (std::uint8_t)(ObservedBoard().numberValue(state) - (adjacent[cell] & result.fixedMines).popcount())});
        unknown.forEachSetBit([&](int other) { ++degree[other]; });
    }
    if (result.cells.size > 1)
        std::sort(result.cells.data, result.cells.data + result.cells.size, [&](int a, int b) { return degree[a] != degree[b] ? degree[a] > degree[b] : a < b; });
    return result;
}

template <int Words> ThrPConstraints::Result<Words> ThrPConstraints::reduce(const Result<Words> &constraints, const ThrPCells<Words> &fixed, const ThrPCells<Words> &newMines) {
    Result<Words> reduced;
    reduced.fixedMines = constraints.fixedMines | newMines;
    reduced.unknown = constraints.unknown & ~fixed;
    reduced.remainingMines = constraints.remainingMines - newMines.popcount();
    reduced.digits = constraints.digits;
    for (std::size_t i = 0; i < constraints.cells.size; ++i)
        if (!fixed.test(constraints.cells[i])) reduced.cells.push_back(constraints.cells[i]);
    for (std::size_t i = 0; i < constraints.equations.size; ++i) {
        const Equation<Words> &equation = constraints.equations[i];
        const ThrPCells<Words> remaining = equation.unknown & ~fixed;
        if (remaining.any())
            reduced.equations.push_back({remaining, (std::uint8_t)(equation.demand - (equation.unknown & newMines).popcount())});
    }
    return reduced;
}

template <int Words> void ThrPConstraints::forEach(const Result<Words> &constraints, ThrPObserver<ThrPCells<Words>> visit) {
    Workspace<Words> &workspace = getWorkspace<Words>();
    using Variable = typename Workspace<Words>::Enumeration::Variable;
    Variable (&vars)[Words * 64] = workspace.enumeration.vars;
    int (&demand)[Words * 64] = workspace.enumeration.demand;
    int (&left)[Words * 64] = workspace.enumeration.left;
    const int cellCount = constraints.cells.size, equationCount = constraints.equations.size;
    for (int e = 0; e < equationCount; ++e) {
        demand[e] = constraints.equations[e].demand;
        left[e] = constraints.equations[e].unknown.popcount();
    }
    for (int i = 0; i < cellCount; ++i) {
        Variable &var = vars[i];
        var.count = 0;
        for (int e = 0; e < equationCount; ++e)
            if (constraints.equations[e].unknown.test(constraints.cells[i])) var.equations[var.count++] = e;
    }

    ThrPCells<Words> mines = constraints.fixedMines;
    auto enumerate = [&](auto &self, int depth, int mineCount) -> void {
        if (depth == cellCount) {
            visit(mines);
            return;
        }
        const Variable &var = vars[depth];
        const int size = cellCount - depth - 1;
        int minimum = mineCount > size;
        int maximum = mineCount > 0;
        for (int i = 0; i < var.count; ++i) {
            const int eq = var.equations[i];
            --left[eq];
            if (demand[eq] > left[eq]) minimum = 1;
            if (!demand[eq]) maximum = 0;
        }
        if (!minimum) self(self, depth + 1, mineCount);
        if (maximum) {
            mines.set(constraints.cells[depth]);
            for (int i = 0; i < var.count; ++i) --demand[var.equations[i]];
            self(self, depth + 1, mineCount - 1);
            for (int i = 0; i < var.count; ++i) ++demand[var.equations[i]];
            mines.reset(constraints.cells[depth]);
        }
        for (int i = 0; i < var.count; ++i) ++left[var.equations[i]];
    };
    enumerate(enumerate, 0, constraints.remainingMines);
}

template <int Words> void ThrPConstraints::sort(const Result<Words> &constraints, vector<ThrPLayout<Words>> &layouts) {
    if (layouts.size < 2) return;
    Workspace<Words> &workspace = getWorkspace<Words>();
    int (&bit)[Words * 64] = workspace.bit;
    const int cellCount = constraints.cells.size;
    for (int i = 0; i < cellCount; ++i) bit[constraints.cells[i]] = cellCount - 1 - i;
    vector<typename Workspace<Words>::Ranked> &sorted = workspace.sorted;
    sorted.resize(layouts.size);
    for (std::size_t i = 0; i < layouts.size; ++i) {
        ThrPCells<Words> order;
        (layouts[i].mines & constraints.unknown).forEachSetBit([&](int cell) { order.set(bit[cell]); });
        sorted[i] = {order, layouts[i]};
    }
    std::sort(sorted.data, sorted.data + sorted.size, [](const typename Workspace<Words>::Ranked &a, const typename Workspace<Words>::Ranked &b) {
        for (int word = Words - 1; word >= 0; --word)
            if (a.order.word(word) != b.order.word(word)) return a.order.word(word) < b.order.word(word);
        return false;
    });
    for (std::size_t i = 0; i < sorted.size; ++i) layouts[i] = sorted[i].layout;
}

template ThrPConstraints::Result<2> ThrPConstraints::build<2>(const ThrPGeometry<2> &, const ObservedBoard::Result &, const Basic::Result &);
template ThrPConstraints::Result<2> ThrPConstraints::reduce<2>(const Result<2> &, const ThrPCells<2> &, const ThrPCells<2> &);
template void ThrPConstraints::forEach<2>(const Result<2> &, ThrPObserver<ThrPCells<2>>);
template void ThrPConstraints::sort<2>(const Result<2> &, vector<ThrPLayout<2>> &);

template ThrPConstraints::Result<4> ThrPConstraints::build<4>(const ThrPGeometry<4> &, const ObservedBoard::Result &, const Basic::Result &);
template ThrPConstraints::Result<4> ThrPConstraints::reduce<4>(const Result<4> &, const ThrPCells<4> &, const ThrPCells<4> &);
template void ThrPConstraints::forEach<4>(const Result<4> &, ThrPObserver<ThrPCells<4>>);
template void ThrPConstraints::sort<4>(const Result<4> &, vector<ThrPLayout<4>> &);

template ThrPConstraints::Result<8> ThrPConstraints::build<8>(const ThrPGeometry<8> &, const ObservedBoard::Result &, const Basic::Result &);
template ThrPConstraints::Result<8> ThrPConstraints::reduce<8>(const Result<8> &, const ThrPCells<8> &, const ThrPCells<8> &);
template void ThrPConstraints::forEach<8>(const Result<8> &, ThrPObserver<ThrPCells<8>>);
template void ThrPConstraints::sort<8>(const Result<8> &, vector<ThrPLayout<8>> &);

} // 命名空间 mss
