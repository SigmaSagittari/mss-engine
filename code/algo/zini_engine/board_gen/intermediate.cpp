#include "algo/zini_engine/board_gen/intermediate.h"

#include <algorithm>
#include <bit>

#include "algo/zini_engine/base/scoring.h"
#include "algo/zini_engine/board_gen/board_draw.h"
#include "algo/zini_engine/board_gen/eff_board_weights.h"
#include "algo/zini_engine/dom/dom_solver.h"
#include "core/compiler.h"

namespace mss::zini {

struct Intermediate::Workspace {
    using Word = BoardBits::Word;
    using Bits = BoardBits::Bits16;

    // 危险：每个 2×2 小块至多遇到一个八连通块。每次先写入再读取前 groups 项。
    Bits initialAreas[64], chainAreas[64];

    // 每格以净收益加 16 编码，最高位标记非负收益。初始净收益 -2，故初值为 14。
    struct ScorePlanes {
        Word layer[5];

        ScorePlanes() : layer{0, ~Word{0}, ~Word{0}, ~Word{0}, 0} {}
    };

    // ------------------------------------------------------------------------
    // 位图贪心状态（GreedyState）
    //
    // 合法上界公式（与初级同源，保证绝不低估真实最小击数）：
    //   clicks(S) = |S| + |M ∩ D(S)| + |I \ D(S)| + K(Z ∪ S)
    // 其中 S 为已选双击中心集合，D(S) 为 S 的 3×3 闭膨胀，K(Z ∪ S) 为零格与 S 的八连通块数。
    // 每条双击链（含所接零区）合并为一个连通块，整条链永远只计 1 次左键启动费。
    // ------------------------------------------------------------------------
    struct GreedyState {
        Bits unpaidMines, uncovered, candidates;
        ScorePlanes scores[4];
        int groups;

        GreedyState(Bits mines, Bits zeros, Bits isolated)
            : unpaidMines(mines), uncovered(isolated), candidates(~(zeros | mines)), groups(0) {}
    };
};

MSS_NOINLINE Intermediate::Workspace &Intermediate::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

bool Intermediate::tryBoard(BoardDraw &draw, Ratio target, bool verifyDom, EffBoardResult &result, long long &domCalls) {
    using Word = Workspace::Word;
    using Bits = Workspace::Bits;
    using enum EffBoardWeights::Intermediate::Feature;

    // 160% 起每 5 个百分点向下选档，超过 220% 只沿用最后一档的筛选参数。
    const int percent = target >= Ratio(11, 5) ? 220 : (int)(100LL * target.numerator / target.denominator);
    const int gateIndex = (percent - 160) / 5;
    const EffBoardWeights::Intermediate::Gate &gate = EffBoardWeights::Intermediate::kGates[gateIndex];

    Bits mines;
    draw.deal(mines);
    // 危险：每级只初始化本级累加的特征。提前返回时，后续特征尚未写入。
    int f[kFeatureCount];
    constexpr Bits kBorder = BoardBits().makeMask<16, 16>([](int r, int c) { return r == 0 || r == 15 || c == 0 || c == 15; });
    constexpr Bits kCorner = BoardBits().makeMask<16, 16>([](int r, int c) { return (r == 0 || r == 15) && (c == 0 || c == 15); });
    BoardBits bits;
    const Bits zeros = ~bits.expand(mines);
    Bits isolated = ~(mines | bits.expand(zeros));
    Bits ones, small;

    // 前筛线性模型：尾三项依次为 (零区欧拉数权重, 孤立格相邻对数权重, 截距)。
    auto evalPreModel = [](const int *weights, const int *features, int n, int zeroEuler, int pairs) {
        int sum = weights[n] * zeroEuler + weights[n + 1] * pairs + weights[n + 2];
        for (int i = 0; i < n; ++i) sum += weights[i] * features[i];
        return sum;
    };

    // 零区欧拉示性数（连通块数 - 内部孔数），零 BFS 近似零区数以估算 3BV：
    // 把每个零格视作闭单位正方形，按从上到下、从左到右依次拼入：
    //   - 若正上(n)、正左(bits.shiftColUp(z))、左上(bits.shiftColUp(n)) 三个方向全不是零，则新启一格（+1）；
    //   - 若正上不是零而右上(bits.shiftColDown(n)) 是零，则与右上角在单一顶点斜向相接，欧拉数需 -1。
    int euler = 0, adjPairs = 0;
    std::fill_n(f, OneCount, 0);
    for (int i = 0; i < 4; ++i) {
        const Word z = zeros.word(i);
        const Word n = bits.northWord(zeros, i);
        const Word iso = isolated.word(i);
        euler += CountBits()(z & ~(n | bits.shiftColUp(z | n))) - CountBits()(z & bits.shiftColDown(n) & ~n);
        adjPairs += bits.adjacentPairsWord(isolated, i);
        f[ZeroCount] += CountBits()(z);
        f[IsolatedCount] += CountBits()(iso);
        f[BorderIsolated] += CountBits()(iso & kBorder.word(i));
        f[BorderMines] += CountBits()(mines.word(i) & kBorder.word(i));
        f[CornerIsolated] += CountBits()(iso & kCorner.word(i));
    }

    // 零区有孔时欧拉数可能为负。先按真实门槛算整击预算，再换成模型的十万分之一击。
    const int approxBV = std::max(0, euler + f[IsolatedCount]);
    const int allowance = (int)(1LL * approxBV * target.denominator / target.numerator) * 100000;
    if (gate.useFive &&
        evalPreModel(EffBoardWeights::Intermediate::kPreStage5, f, 5, euler, adjPairs) > allowance + gate.firstSlack) return false;

    // 用 3×3 全加器一次算出所有数字 1（ones）、1/2（small）与 >=3（large）。
    std::fill(f + OneCount, f + IsolatedNotNearOne, 0);
    for (int i = 0; i < 4; ++i) {
        const BoardBits::Count3x3<Word> mineCnt = bits.count3x3Word(mines, i);
        const Word m = mines.word(i), z = zeros.word(i);
        const Word sm = ~(m | z | mineCnt.atLeast3());
        const Word one = sm & mineCnt.one;
        const Word large = ~(m | z | sm);
        small.word(i) = sm;
        ones.word(i) = one;
        f[OneCount] += CountBits()(one);
        f[LargeDigitCount] += CountBits()(large);
        f[IsolatedOneCount] += CountBits()(one & isolated.word(i));
        f[IsolatedLargeCount] += CountBits()(large & isolated.word(i));
    }
    if (!gate.useFive &&
        evalPreModel(EffBoardWeights::Intermediate::kPreStage9, f, 9, euler, adjPairs) > allowance + gate.firstSlack) return false;

    // 第二趟：统计孤立格是否被 1/2 覆盖，以及高收益数字 1（3×3 内含 >=3..6 个孤立格）的联合覆盖能力。
    std::fill(f + IsolatedNotNearOne, f + CoverByOne3, 0);
    Bits highYieldOnes[4];
    for (int i = 0; i < 4; ++i) {
        const Word nearOne = bits.expandWord(ones, i);
        const Word iso = isolated.word(i), m = mines.word(i);
        f[IsolatedNotNearOne] += CountBits()(iso & ~nearOne);
        f[IsolatedNotNearSmall] += CountBits()(iso & ~bits.expandWord(small, i));
        f[MinesNearIsolated] += CountBits()(m & bits.expandWord(isolated, i));
        f[MinesNotNearOne] += CountBits()(m & ~nearOne);

        const BoardBits::Count3x3<Word> isoCnt = bits.count3x3Word(isolated, i);
        const Word one = ones.word(i);
        highYieldOnes[0].word(i) = one & isoCnt.atLeast3();
        highYieldOnes[1].word(i) = one & isoCnt.atLeast4;
        highYieldOnes[2].word(i) = one & isoCnt.atLeast5();
        highYieldOnes[3].word(i) = one & isoCnt.atLeast6();
    }
    for (int k = 0; k < 4; ++k)
        f[CoverByOne3 + k] = (isolated & bits.expand(highYieldOnes[k])).popcount();

    if (evalPreModel(EffBoardWeights::Intermediate::kPreFull17, f, 17, euler, adjPairs) > allowance + gate.fullSlack) return false;

    Workspace &workspace = getWorkspace();
    Bits *initialAreas = workspace.initialAreas, *chainAreas = workspace.chainAreas;
    auto update = [](Word (&layer)[5], Word mask, bool add) {
        for (Word &plane : layer) {
            const Word old = plane;
            plane ^= mask;
            mask &= add ? old : ~old;
        }
    };
    auto adjustScore = [&](Workspace::GreedyState &state, const Bits &mask, bool add) {
        for (int i = 0; i < 4; ++i)
            if (mask.word(i)) update(state.scores[i].layer, mask.word(i), add);
    };

    // 每个中心从 -2 分起，加上附近的孤立格数和能接通的零区数，再扣去雷数。
    auto initScoresAndZeros = [&](Workspace::GreedyState &state, Bits *areas, Bits remaining) {
        for (int i = 0; i < 4; ++i) {
            auto accumulate3x3 = [&](const Bits &source, bool add) {
                auto addRow = [&](Word row) {
                    update(state.scores[i].layer, row, add);
                    update(state.scores[i].layer, bits.shiftColUp(row), add);
                    update(state.scores[i].layer, bits.shiftColDown(row), add);
                };
                addRow(bits.northWord(source, i));
                addRow(source.word(i));
                addRow(bits.southWord(source, i));
            };
            accumulate3x3(state.uncovered, true);
            accumulate3x3(state.unpaidMines, false);
        }
        while (remaining.any()) {
            Bits &halo = areas[state.groups++];
            bits.floodOne(remaining, halo);
            adjustScore(state, halo, true);
        }
    };
    // 允许零收益时可以靠平移中心接通两条链。没有可选的中心时返回 -1。
    auto selectBestCenter = [&](Workspace::GreedyState &state, bool reverse, bool allowNeutral) {
        int bestGain = allowNeutral ? -1 : 0;
        int bestCell = -1;
        for (int step = 0; step < 4; ++step) {
            const int i = reverse ? 3 - step : step;
            const Word *plane = state.scores[i].layer;
            // 先用第 4 层（收益 >= 0 标志）过滤掉所有负收益格。
            Word mask = plane[4] & state.candidates.word(i);
            if (!mask) continue;
            // 按字典序从高位 bit 3 往低位 bit 0 逐层收窄 mask：
            // 只要当前位存在为 1 的候选格，就丢弃该位为 0 的格，4 步即可锁定块内最大值。
            int gain = 0;
            for (int bit = 3; bit >= 0; --bit) {
                const Word higher = mask & plane[bit];
                gain = 2 * gain + (higher != 0);
                if (higher) mask = higher;
            }
            if (gain <= bestGain) continue;
            bestGain = gain;
            bestCell = i * 64 + (reverse ? 63 - std::countl_zero(mask) : std::countr_zero(mask));
        }
        if (bestCell < 0) return -1;

        Bits point;
        point.set(bestCell);
        state.candidates ^= point;
        const Bits area = bits.expand(point);

        // 选中该中心后：
        //   - 其周围尚未插旗的雷现在被插上旗 -> 这些雷的 3×3 邻居以后共用这面旗，净收益各 +1；
        //   - 其周围尚未覆盖的孤立格已被打开 -> 这些孤立格的 3×3 邻居以后再覆盖它们不再省击，净收益各 -1。
        auto applyArea = [&](Bits &remaining, bool add) {
            const Bits touched = remaining & area;
            remaining ^= touched;
            touched.forEachSetBit([&](int c) {
                Bits single;
                single.set(c);
                adjustScore(state, bits.expand(single), add);
            });
        };
        applyArea(state.unpaidMines, true);
        applyArea(state.uncovered, false);

        // 实时合并双击链：找出所有覆盖到 bestCell 的旧连通块，把它们合成同一条链。
        // 关键细节：如果某格同时落在新合并进来的块与已有 joined 的交集里，它原本能桥接两个不同块（加 2 分），
        // 现在这两个块已经合二为一，它只能再桥接 1 个块，因此对交集格扣 1 分；
        // 新扩张出的外围区域（area \ joined）原本不连该链，现在连上了，因此加 1 分。
        Bits joined;
        const int cellWord = bestCell >> 6;
        const Word cellBit = Word{1} << (bestCell & 63);
        for (int i = state.groups - 1; i >= 0; --i) {
            if (!(chainAreas[i].word(cellWord) & cellBit)) continue;
            if (joined.any()) adjustScore(state, chainAreas[i] & joined, false);
            joined |= chainAreas[i];
            chainAreas[i] = chainAreas[--state.groups];
        }
        adjustScore(state, area.without(joined), true);
        chainAreas[state.groups++] = joined | area;
        return bestGain;
    };

    Workspace::GreedyState base(mines, zeros, isolated);
    initScoresAndZeros(base, initialAreas, zeros);

    const int threeBV = f[ThreeBV] = base.groups + f[IsolatedCount];
    f[ZeroRegions] = base.groups;

    const int budget = Scoring().budget(threeBV, target);
    int bestClicks = threeBV;
    Bits bestSelected;

    auto finish = [&]() {
        result.dom = -1;
        if (verifyDom && (bestClicks > budget || !base.groups)) {
            // 危险：只在送 DOM 前逐字写入有效零区，省去逐盘清零及逐格编号。
            std::uint64_t openings[64 * 4];
            for (int j = 0; j < base.groups; ++j)
                for (int w = 0; w < 4; ++w) openings[4 * j + w] = initialAreas[j].word(w) & zeros.word(w);
            ++domCalls;
            result.dom = Dom().minimum(16, 16, {&mines.word(0), 4}, {&isolated.word(0), 4},
                                       {openings, 4 * base.groups}, budget);
            if (result.dom < 0) return false;
        }
        result.mines.resize(16, 16, 0);
        mines.forEachSetBit([&](int cell) { result.mines[0][cell] = 1; });
        Bits largest;
        for (int j = 0; j < base.groups; ++j) {
            const Bits region = initialAreas[j] & zeros;
            if (region.popcount() > largest.popcount()) largest = region;
        }
        result.seed = draw.seed;
        result.opening.clear();
        largest.forEachSetBit([&](int cell) { result.opening.push_back(cell); });
        result.threeBV = threeBV;
        return true;
    };

    // 后筛线性模型：首项为截距，其余依次对应 Feature 0..n-1。
    auto evalPostModel = [](const int *weights, const int *features, int n) {
        int sum = weights[0];
        for (int i = 0; i < n; ++i) sum += weights[i + 1] * features[i];
        return sum;
    };

    // 单向贪心：先只选严格省击的中心，再放行收益为 0 的中心帮忙搭桥连接区域。
    auto runGreedy = [&](bool reverse, int baseFeatIndex) {
        Workspace::GreedyState state = base;
        std::copy_n(initialAreas, base.groups, chainAreas);

        int clicks = threeBV, gain = 0, moves = 0;
        while ((gain = selectBestCenter(state, reverse, false)) > 0) {
            clicks -= gain;
            ++moves;
        }
        Bits neutral;
        for (int i = 0; i < 4; ++i) neutral.word(i) = state.scores[i].layer[4] & state.candidates.word(i);

        f[baseFeatIndex + 0] = clicks;
        f[baseFeatIndex + 1] = state.uncovered.popcount();
        f[baseFeatIndex + 2] = 40 - state.unpaidMines.popcount();
        f[baseFeatIndex + 3] = state.groups;
        f[baseFeatIndex + 4] = moves;
        f[baseFeatIndex + 5] = neutral.popcount();
        f[baseFeatIndex + 6] = (bits.expand(neutral) & state.uncovered).popcount();
        if (clicks < bestClicks) {
            bestSelected = base.candidates ^ state.candidates;
            bestClicks = clicks;
        }
        while ((gain = selectBestCenter(state, reverse, true)) >= 0) clicks -= gain;
        f[baseFeatIndex + 7] = clicks;
        if (clicks < bestClicks) {
            bestSelected = base.candidates ^ state.candidates;
            bestClicks = clicks;
        }
    };

    // 正序贪心 -> 若未打通且回归判断无希望，直接跳过逆序贪心与后续阶段。
    runGreedy(false, FwdClicks);
    if (bestClicks <= budget) return finish();
    if ((f[FwdFinalClicks] - budget) * 10000 -
        evalPostModel(EffBoardWeights::Intermediate::kPostAfterForward, f, 27) > gate.forwardCut) return false;

    // 逆序贪心 -> 若未打通，提取残余特征判断是否值得跑局部悔棋替换。
    runGreedy(true, RevClicks);
    if (bestClicks <= budget) return finish();

    // 比较两次贪心后，检查剩下的孤立格和未插旗的雷。
    {
        const Bits allCandidates = ~(zeros | mines);
        const Bits area = bits.expand(bestSelected);
        const Bits uncovered = isolated.without(area);
        const Bits unpaid = mines.without(area);
        const Bits nearby = bits.expand(uncovered) & allCandidates;
        const Bits alreadyFlagged = ~bits.expand(unpaid);

        f[BestClicks] = bestClicks;
        f[SavedByGreedy] = f[ThreeBV] - bestClicks;
        f[BestUncovered] = uncovered.popcount();
        f[BestUnpaidMines] = unpaid.popcount();
        f[BestSelectedCenters] = bestSelected.popcount();
        f[UncoveredOnes] = (uncovered & ones).popcount();
        f[UncoveredSmall] = (uncovered & small).popcount();
        f[NearbyFlaggedCenters] = (nearby & alreadyFlagged).popcount();
        f[UncoveredFlagged] = (uncovered & alreadyFlagged).popcount();
        f[NearbyInCoveredArea] = (nearby & area).popcount();
        f[NearbyOnes] = (nearby & ones).popcount();

        std::fill(f + PairFlagCheapCenters, f + RepairedClicks, 0);
        for (int i = 0; i < 4; ++i) {
            const BoardBits::Count3x3<Word> leftCnt = bits.count3x3Word(uncovered, i);
            const BoardBits::Count3x3<Word> mineCnt = bits.count3x3Word(unpaid, i);
            const BoardBits::Count3x3<Word> selCnt = bits.count3x3Word(bestSelected, i);
            const Word reachTwo = (leftCnt.two | leftCnt.atLeast4) & nearby.word(i);
            f[PairFlagCheapCenters] += CountBits()(reachTwo & ~(mineCnt.two | mineCnt.atLeast4));
            f[PairReachCenters] += CountBits()(reachTwo);
            f[UncoveredAdjPairs] += bits.adjacentPairsWord(uncovered, i);
            f[MultiCoveredIsolated] += CountBits()(isolated.word(i) & (selCnt.two | selCnt.atLeast4));
        }
    }
    if ((bestClicks - budget) * 10000 -
        evalPostModel(EffBoardWeights::Intermediate::kPostAfterBoth, f, 50) > gate.bothCut) return false;

    // 每次撤回一个中心，先试一次替换，再放回原中心继续贪心。仅保留省击的替换。
    Bits todo = bestSelected;
    while (todo.any() && bestClicks > budget) {
        Bits removed = todo.lowestBit();
        todo ^= removed;
        const Bits keep = bestSelected ^ removed;
        const Bits keptArea = bits.expand(keep);

        Workspace::GreedyState state(mines.without(keptArea), zeros | keep, isolated.without(keptArea));
        initScoresAndZeros(state, chainAreas, zeros | keep);
        state.candidates = state.candidates.without(mines | removed);

        int cost = keep.popcount() + (mines & keptArea).popcount() + state.groups + state.uncovered.popcount();
        int gain = selectBestCenter(state, false, false);
        const bool replaced = gain > 0;
        if (replaced) {
            cost -= gain;
            state.candidates |= removed;
            while ((gain = selectBestCenter(state, false, false)) > 0) cost -= gain;
        }
        if (cost < bestClicks) {
            bestClicks = cost;
            bestSelected = replaced ? ~(state.candidates | mines | zeros) : keep;
            todo &= bestSelected;
        }
    }
    if (bestClicks > budget && !verifyDom) return false;
    f[RepairedClicks] = bestClicks;
    const int gap = bestClicks - budget;
    if (gap <= 0) return finish();

    if (gate.byGap) {
        if (gap > 6 || evalPostModel(EffBoardWeights::Intermediate::kPostByGap[gap - 1], f, 51) < gate.finalCut) return false;
    } else {
        if (gap * 10000 - evalPostModel(EffBoardWeights::Intermediate::kPostAfterRepair, f, 51) > gate.finalCut) return false;
    }
    return finish();
}

} // 命名空间 mss::zini
