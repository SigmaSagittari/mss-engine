#include "algo/thrp_engine/effboard_finder/splitting/splitting.h"

#include "algo/thrp_engine/dom/dom.h"
#include "algo/thrp_engine/effboard_finder/eff_opening.h"

namespace mss {

template <int Cols> Splitting<Cols>::Splitting()
    : geometry(16, Cols, mineCount), grid(16, Cols, 0), stack{}, depth(0), swaps(0) {}

template <int Cols> int Splitting<Cols>::gateAt(int index) const {
    static constexpr int intermediate[] = {1510, 1633, 1725, 1800, 1867, 1926, 1980, 2024, 2074, 2117,
                             2158, 2200, 2230, 2260, 2290, 2320, 2350, 2380, 2410, 2440, 2470, 2500};
    // 高级前十层按自然样本严格过线率约 4 的负层数次方取分位点，之后每层增加 2.5 个百分点。
    static constexpr int advanced[] = {1581, 1664, 1725, 1775, 1818, 1855, 1890, 1922, 1951, 1977, 2002};
    const int *gates = Cols == 16 ? intermediate : advanced;
    return index < initial ? gates[index] : gates[initial - 1] + (index - initial + 1) * (Cols == 16 ? 30 : 25);
}

template <int Cols> typename Splitting<Cols>::Score Splitting<Cols>::evaluate(const Mask &mines, int gate, Tree &tree, std::atomic<Count> &liveCalls) {
    Mask zero = Mask(cells) & ~(mines | geometry.neighborsOf(mines));
    Mask single = Mask(cells) & ~(zero | mines);
    int bv = 0;
    while (zero.any()) {
        single &= ~geometry.takeComponent(zero).neighbors;
        ++bv;
    }
    bv += single.popcount();
    ++tree.calls;
    liveCalls.fetch_add(1, std::memory_order_relaxed);
    ThrPDom::Result r = ThrPDom().minimum(geometry.board, mines, {}, (1000 * bv - 1) / gate);
    // 未过线只需一个大于全部安全格数的点击数。
    return {bv, r.found() ? r.clicks : cells + 1};
}

template <int Cols> bool Splitting<Cols>::advance(Tree &tree, Count limit, double target, std::atomic<Count> &calls) {
    Frame &frame = stack[depth];
    Layout &next = frame.board;
    const int threshold = gateAt(depth);
    const bool final = target > 0 && threshold / 10. >= target;
    if (!depth) {
        rng.seed(tree.seed);
        frame.binary = 0;
        next.mines = Mask();
        for (int i = 0; i < cells; ++i) next.order[i] = i;
        for (int i = 0; i < mineCount; ++i) {
            std::swap(next.order[i], next.order[std::uniform_int_distribution<int>(i, cells - 1)(rng)]);
            next.mines.set(next.order[i]);
        }
        next.score = evaluate(next.mines, final ? 999 : threshold, tree, calls);
    } else {
        Frame &parent = stack[depth - 1];
        if (!swaps) {
            --parent.remaining;
            next = parent.board;
        }
        const int gate = gateAt(depth - 1);
        if (swaps < 4) {
            int a = std::uniform_int_distribution<int>(0, mineCount - 1)(rng);
            int z = std::uniform_int_distribution<int>(mineCount, cells - 1)(rng);
            Mask trial = next.mines;
            trial.reset(next.order[a]);
            trial.set(next.order[z]);
            bool passed = false;
            if (depth <= 6 && swaps < 3) {
                grid.fill(0);
                trial.forEachSetBit([&](int pos) { grid[pos / Cols][pos % Cols] = 1; });
                EffOpening::Estimate e = EffOpening().estimate(grid, (gate + 9) / 10);
                passed = 1000 * e.threeBV > gate * e.clicks;
            }
            if (passed) {
                ++tree.shortcuts;
                next.score = {0, 0}; // 仅证明过线，离开本层前须补算。
            } else {
                Score score = evaluate(trial, gate, tree, calls);
                passed = score.above(gate);
                if (passed) next.score = score;
            }
            if (passed) {
                std::swap(next.order[a], next.order[z]);
                next.mines = trial;
            }
            if (++swaps < 4 || !next.score.clicks) return false;
        }
        swaps = 0;
        if (!next.score.clicks) next.score = evaluate(next.mines, final ? gate : threshold, tree, calls);
    }
    frame.node = ++tree.nodes;
    if (!final && next.score.above(threshold)) {
        ++tree.survivors[depth];
        const bool binary = tree.calls > 20000 || (threshold >= (Cols == 16 ? 2500 : 2200) && tree.calls > limit);
        frame.remaining = binary ? 2 : 4;
        if (binary && !tree.firstBinary) tree.firstBinary = frame.node;
        stack[++depth].binary = frame.binary + binary;
        return false;
    }
    // 兄弟节点沿用父节点作决定时的分裂数，暂停不会重抽或改变路径权重。
    while (depth && !stack[depth - 1].remaining) --depth;
    return !target || (final && next.score.clicks <= cells && 100. * next.score.bv / next.score.clicks >= target);
}

template struct Splitting<16>;
template struct Splitting<30>;

} // 命名空间 mss
