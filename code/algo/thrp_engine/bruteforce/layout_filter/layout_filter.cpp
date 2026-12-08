#include "algo/thrp_engine/bruteforce/layout_filter/layout_filter.h"

#include <algorithm>

#include "algo/thrp_engine/bruteforce/layout_filter/joint_filter.h"
#include "algo/thrp_engine/dom/dom.h"
#include "core/compiler.h"

namespace mss::thrp {

template <int Words> struct LayoutFilter::Enumeration {
    struct Buffers {
        struct Balance { int demand, remaining; };
        struct Variable { int count; int equations[8]; };

        // 危险：复用数组时省去整盘清零。enumerate 按本次变量和方程数量填充有效前缀。
        Variable vars[Words * 64];
        Balance equations[Words * 64];
    };

    const Board::Geometry<Words> &geometry;
    const BoardState<Words> &boardState;
    int spent, percent;
    LayoutFilter::Result<Words> &result;
    const std::function<void(const LayoutFilter::Progress &)> &publish;
    unsigned long long examined;

    void evaluate(const Cells<Words> &mines);
    void enumerate(const Constraints<Words> &constraints);
    void place(const vector<int> &cells, int depth, int minesLeft, Cells<Words> &mines,
               const typename Buffers::Variable (&vars)[Words * 64], typename Buffers::Balance (&equations)[Words * 64]);
    void report() const {
        if (publish) publish({examined, result.layouts.size, result.domCalls, result.nodes});
    }
    int threeBV(const Cells<Words> &mines) const;
};

template <int Words> struct LayoutFilter::Workspace {
    typename Enumeration<Words>::Buffers enumeration;
    struct Ranked {
        Cells<Words> order;
        Layout<Words> layout;
    };
    vector<Ranked> sorted;
};

template <int Words> MSS_NOINLINE LayoutFilter::Workspace<Words> &LayoutFilter::getWorkspace() {
    static thread_local Workspace<Words> workspace;
    return workspace;
}

template <int Words>
LayoutFilter::Constraints<Words> LayoutFilter::buildConstraints(const Board::Geometry<Words> &geometry,
        const probability::ObservedBoard::Result &board, const probability::Basic::Result &basic, Cells<Words> &revealed) {
    const int n = geometry.board.cells;
    Constraints<Words> result;
    result.digits.resize(n);
    int degree[Words * 64]{};
    probability::ObservedBoard observed;
    for (int cell = 0; cell < n; ++cell) {
        const probability::ObservedBoard::CellState value = board.cells[0][cell];
        if (observed.isNumber(value)) {
            result.digits[cell] = observed.numberValue(value);
            revealed.set(cell);
        } else result.digits[cell] = unrevealedDigit;
        const probability::Basic::Mark mark = basic.marks[0][cell];
        if (mark == probability::Basic::Mark::F) result.fixedMines.set(cell);
        if (mark == probability::Basic::Mark::H || mark == probability::Basic::Mark::T) {
            result.unknown.set(cell);
            result.cells.push_back(cell);
        }
    }
    result.remainingMines = board.totalMines - basic.mineSum;
    const vector<Cells<Words>> &adjacent = geometry.adjacent();
    revealed.forEachSetBit([&](int cell) {
        const int digit = result.digits[cell];
        const Cells<Words> unknown = adjacent[cell] & result.unknown;
        if (!unknown.any()) return;
        result.equations.push_back({unknown, (unsigned char)(digit - (adjacent[cell] & result.fixedMines).popcount())});
        unknown.forEachSetBit([&](int other) { ++degree[other]; });
    });
    if (result.cells.size > 1)
        std::sort(result.cells.data, result.cells.data + result.cells.size, [&](int a, int b) { return degree[a] != degree[b] ? degree[a] > degree[b] : a < b; });
    return result;
}

template <int Words> void LayoutFilter::orderLayouts(const Constraints<Words> &constraints, vector<LayoutFilter::Layout<Words>> &layouts) {
    if (layouts.size < 2) return;
    vector<typename Workspace<Words>::Ranked> &sorted = getWorkspace<Words>().sorted;
    int bit[Words * 64];
    const int cellCount = constraints.cells.size;
    for (int i = 0; i < cellCount; ++i) bit[constraints.cells[i]] = cellCount - 1 - i;
    sorted.resize(layouts.size);
    std::transform(layouts.data, layouts.data + layouts.size, sorted.data, [&](const LayoutFilter::Layout<Words> &layout) {
        Cells<Words> order;
        (layout.mines & constraints.unknown).forEachSetBit([&](int cell) { order.set(bit[cell]); });
        return typename Workspace<Words>::Ranked{order, layout};
    });
    std::sort(sorted.data, sorted.data + sorted.size, [](const typename Workspace<Words>::Ranked &a, const typename Workspace<Words>::Ranked &b) {
        for (int word = Words - 1; word >= 0; --word)
            if (a.order.word(word) != b.order.word(word)) return a.order.word(word) < b.order.word(word);
        return false;
    });
    std::transform(sorted.data, sorted.data + sorted.size, layouts.data, [](const typename Workspace<Words>::Ranked &entry) {
        return entry.layout;
    });
}

template <int Words> int LayoutFilter::Enumeration<Words>::threeBV(const Cells<Words> &mines) const {
    const int cells = geometry.board.cells;
    Cells<Words> zeros = Cells<Words>(cells) & ~(mines | geometry.neighborsOf(mines));
    Cells<Words> covered = mines | zeros;
    int count = 0;
    while (zeros.any()) {
        covered |= geometry.takeComponent(zeros).neighbors;
        ++count;
    }
    return count + cells - covered.popcount();
}

template <int Words>
void LayoutFilter::Enumeration<Words>::evaluate(const Cells<Words> &mines) {
    ++examined;
    const int bv = threeBV(mines);
    const int budget = percent ? 100 * bv / percent - spent : 2 * geometry.board.cells;
    if (budget >= 0) {
        const ThrPDom::Result dom = ThrPDom().minimum(geometry.board, mines, boardState, budget);
        result.domCalls += dom.checkedExactly();
        if (dom.found()) result.layouts.push_back({mines, bv, dom.clicks});
    }
    if ((examined & 511) == 0) report();
}

template <int Words>
void LayoutFilter::Enumeration<Words>::place(const vector<int> &cells, int depth, int minesLeft, Cells<Words> &mines,
        const typename Buffers::Variable (&vars)[Words * 64], typename Buffers::Balance (&equations)[Words * 64]) {
    if (depth == (int)cells.size) {
        evaluate(mines);
        return;
    }
    const typename Buffers::Variable &var = vars[depth];
    const int usedCount = var.count;
    bool canSkip = minesLeft < (int)cells.size - depth, canTake = minesLeft > 0;
    for (int i = 0; i < usedCount; ++i) {
        const int e = var.equations[i];
        canSkip &= --equations[e].remaining >= equations[e].demand;
        canTake &= equations[e].demand > 0;
    }
    if (canSkip) place(cells, depth + 1, minesLeft, mines, vars, equations);
    if (canTake) {
        mines.set(cells[depth]);
        for (int i = 0; i < usedCount; ++i) --equations[var.equations[i]].demand;
        place(cells, depth + 1, minesLeft - 1, mines, vars, equations);
        mines.reset(cells[depth]);
    }
    for (int i = 0; i < usedCount; ++i) {
        const int e = var.equations[i];
        ++equations[e].remaining;
        equations[e].demand += canTake;
    }
}

template <int Words>
void LayoutFilter::Enumeration<Words>::enumerate(const Constraints<Words> &constraints) {
    // 变量和方程各最多一盘格数，枚举结束后丢弃各方程的余额。
    Buffers &buffers = LayoutFilter().getWorkspace<Words>().enumeration;
    typename Buffers::Variable (&variables)[Words * 64] = buffers.vars;
    typename Buffers::Balance (&equations)[Words * 64] = buffers.equations;
    const int count = constraints.cells.size;
    int byCell[Words * 64];
    for (int i = 0; i < count; ++i) {
        byCell[constraints.cells[i]] = i;
        variables[i].count = 0;
    }
    for (int e = 0; e < (int)constraints.equations.size; ++e) {
        const typename Constraints<Words>::Equation &source = constraints.equations[e];
        equations[e] = {source.demand, source.unknown.popcount()};
        source.unknown.forEachSetBit([&](int cell) {
            typename Buffers::Variable &var = variables[byCell[cell]];
            var.equations[var.count++] = e;
        });
    }
    Cells<Words> mines = constraints.fixedMines;
    place(constraints.cells, 0, constraints.remainingMines, mines, variables, equations);
}

template <int Words>
void LayoutFilter::select(const probability::ObservedBoard::Result &board, const probability::Basic::Result &basic,
        const DynamicBitset &flags, int spent, const Config &config, Result<Words> &result,
        const std::function<void(const Progress &)> &progress) {
    const int rows = board.cells.rows(), cols = board.cells.cols();
    vector<Layout<Words>> &matches = result.layouts;
    matches.size = result.domCalls = result.nodes = 0;
    if (config.minThrPPercent && spent > 100 * (rows * cols - board.totalMines) / config.minThrPPercent) return;

    const Board::Geometry<Words> geometry(rows, cols, board.totalMines);
    BoardState<Words> boardState{};
    flags.forEachSetBit([&](int cell) { boardState.flags.set(cell); });
    const Constraints<Words> constraints = buildConstraints(geometry, board, basic, boardState.revealed);
    if (config.minThrPPercent && config.jointMemoryBytes) {
        std::function<void(const unsigned long long &)> notifyNodes;
        if (progress) notifyNodes = [&](const unsigned long long &nodes) { progress({0, 0, 0, nodes}); };
        const JointFilter::Result joint = JointFilter().select(geometry, boardState, spent, constraints, config, matches, notifyNodes);
        result.nodes = joint.visited;
        if (joint.completed) {
            orderLayouts(constraints, matches);
            if (progress) progress({joint.legal, matches.size, 0, result.nodes});
            return;
        }
    }

    Enumeration<Words> scan{geometry, boardState, spent, config.minThrPPercent, result, progress, 0};
    scan.enumerate(constraints);
    scan.report();
}

template void LayoutFilter::select<2>(const probability::ObservedBoard::Result &, const probability::Basic::Result &, const DynamicBitset &,
    int, const Config &, Result<2> &, const std::function<void(const Progress &)> &);
template void LayoutFilter::select<4>(const probability::ObservedBoard::Result &, const probability::Basic::Result &, const DynamicBitset &,
    int, const Config &, Result<4> &, const std::function<void(const Progress &)> &);
template void LayoutFilter::select<8>(const probability::ObservedBoard::Result &, const probability::Basic::Result &, const DynamicBitset &,
    int, const Config &, Result<8> &, const std::function<void(const Progress &)> &);

} // 命名空间 mss::thrp
