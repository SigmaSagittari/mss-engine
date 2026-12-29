#include "algo/thrp_engine/board_gen/intermediate.h"

#include <algorithm>
#include <bit>

#include "algo/thrp_engine/base/scoring.h"
#include "algo/thrp_engine/board_gen/board_draw.h"
#include "algo/thrp_engine/board_gen/eff_board_weights.h"
#include "algo/thrp_engine/dom/dom_solver.h"
#include "core/compiler.h"

namespace mss::thrp {

struct Intermediate::Workspace {
    using Word = BoardBits::Word;
    using Bits = BoardBits::Bits16;
    using Feat = board_weights::intermediate::Feature;

    struct Board {
        Bits mines, zeros, isolated, ones, small;
    };

    // 每个 2×2 小块至多遇到一个八连通块。每次先写入再读取前 groups 项。
    Bits initialAreas[64], chainAreas[64];

    // 每格以净收益加 16 编码，最高位标记非负收益。初始净收益 -2，故初值为 14。
    struct ScorePlanes {
        Word layer[5];

        ScorePlanes() : layer{0, ~Word{0}, ~Word{0}, ~Word{0}, 0} {}

        void update(Word mask, bool add) {
            for (Word &plane : layer) {
                const Word old = plane;
                plane ^= mask;
                mask &= add ? old : ~old;
            }
        }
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

        void adjustScore(const Bits &mask, bool add) {
            for (int i = 0; i < 4; ++i)
                if (mask.word(i)) scores[i].update(mask.word(i), add);
        }

        // 初始化 256 格的净省击数：基准 -2 + 邻域内孤立格数 - 邻域内雷数 + 接触到的不同零区数。
        void initScoresAndZeros(Bits *chainAreas, Bits zeros) {
            BoardBits bits;
            for (int i = 0; i < 4; ++i) {
                auto accumulate3x3 = [&](const Bits &bits, bool add) {
                    auto addRow = [&](Word row) {
                        scores[i].update(row, add);
                        scores[i].update(BoardBits().shiftColUp(row), add);
                        scores[i].update(BoardBits().shiftColDown(row), add);
                    };
                    addRow(BoardBits().northWord(bits, i));
                    addRow(bits.word(i));
                    addRow(BoardBits().southWord(bits, i));
                };
                accumulate3x3(uncovered, true);
                accumulate3x3(unpaidMines, false);
            }
            while (zeros.any()) {
                Bits &halo = chainAreas[groups++];
                bits.floodOne(zeros, halo);
                adjustScore(halo, true);
            }
        }

        // 从 4 个 64 格块中挑出当前收益最高的候选双击中心，并实时更新邻格得分与双击链合并。
        // 若 allowNeutral 为 true，允许选择收益恰好为 0 的中心（虽不降总击数，但能把孤立区域连进链里）。
        // 无可选中心时返回 -1。
        int selectBestCenter(Bits *chainAreas, bool reverse, bool allowNeutral) {
            int bestGain = allowNeutral ? -1 : 0;
            int bestCell = -1;
            for (int step = 0; step < 4; ++step) {
                const int i = reverse ? 3 - step : step;
                const Word *plane = scores[i].layer;
                // 先用第 4 层（收益 >= 0 标志）过滤掉所有负收益格。
                Word mask = plane[4] & candidates.word(i);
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
            candidates ^= point;
            const Bits area = BoardBits().expand(point);

            // 选中该中心后：
            //   - 其周围尚未插旗的雷现在被插上旗 -> 这些雷的 3×3 邻居以后共用这面旗，净收益各 +1；
            //   - 其周围尚未覆盖的孤立格已被打开 -> 这些孤立格的 3×3 邻居以后再覆盖它们不再省击，净收益各 -1。
            auto applyArea = [&](Bits &remaining, bool add) {
                const Bits touched = remaining & area;
                remaining ^= touched;
                touched.forEachSetBit([&](int c) {
                    Bits single;
                    single.set(c);
                    adjustScore(BoardBits().expand(single), add);
                });
            };
            applyArea(unpaidMines, true);
            applyArea(uncovered, false);

            // 实时合并双击链：找出所有覆盖到 bestCell 的旧连通块，把它们合成同一条链。
            // 关键细节：如果某格同时落在新合并进来的块与已有 joined 的交集里，它原本能桥接两个不同块（加 2 分），
            // 现在这两个块已经合二为一，它只能再桥接 1 个块，因此对交集格扣 1 分；
            // 新扩张出的外围区域（area \ joined）原本不连该链，现在连上了，因此加 1 分。
            Bits joined;
            const int cellWord = bestCell >> 6;
            const Word cellBit = Word{1} << (bestCell & 63);
            for (int i = groups - 1; i >= 0; --i) {
                if (!(chainAreas[i].word(cellWord) & cellBit)) continue;
                if (joined.any()) adjustScore(chainAreas[i] & joined, false);
                joined |= chainAreas[i];
                chainAreas[i] = chainAreas[--groups];
            }
            adjustScore(area.without(joined), true);
            chainAreas[groups++] = joined | area;
            return bestGain;
        }
    };
};

MSS_NOINLINE Intermediate::Workspace &Intermediate::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

template <class State>
bool Intermediate::preScreen(State &board, int gateIndex, int *f) {
    using Bits = Workspace::Bits;
    using Word = Workspace::Word;
    using Feat = Workspace::Feat;
    using namespace board_weights::intermediate;
    constexpr Bits kBorder = BoardBits().makeMask<16, 16>([](int r, int c) { return r == 0 || r == 15 || c == 0 || c == 15; });
    constexpr Bits kCorner = BoardBits().makeMask<16, 16>([](int r, int c) { return (r == 0 || r == 15) && (c == 0 || c == 15); });
    BoardBits bits;
    const Bits &mines = board.mines;
    Bits &zeros = board.zeros, &isolated = board.isolated, &ones = board.ones, &small = board.small;
    zeros = ~bits.expand(mines);
    isolated = ~(mines | bits.expand(zeros));

    // 前筛线性模型：尾三项依次为 (零区欧拉数权重, 孤立格相邻对数权重, 截距)。
    auto evalPreModel = [](const int *weights, const int *f, int n, int euler, int pairs) {
        int sum = weights[n] * euler + weights[n + 1] * pairs + weights[n + 2];
        for (int i = 0; i < n; ++i) sum += weights[i] * f[i];
        return sum;
    };

    // 零区欧拉示性数（连通块数 - 内部孔数），零 BFS 近似零区数以估算 3BV：
    // 把每个零格视作闭单位正方形，按从上到下、从左到右依次拼入：
    //   - 若正上(n)、正左(bits.shiftColUp(z))、左上(bits.shiftColUp(n)) 三个方向全不是零，则新启一格（+1）；
    //   - 若正上不是零而右上(bits.shiftColDown(n)) 是零，则与右上角在单一顶点斜向相接，欧拉数需 -1。
    int euler = 0, adjPairs = 0;
    std::fill_n(f, Feat::OneCount, 0);
    for (int i = 0; i < 4; ++i) {
        const Word z = zeros.word(i);
        const Word n = bits.northWord(zeros, i);
        const Word iso = isolated.word(i);
        euler += CountBits()(z & ~(n | bits.shiftColUp(z | n))) - CountBits()(z & bits.shiftColDown(n) & ~n);
        adjPairs += bits.adjacentPairsWord(isolated, i);
        f[Feat::ZeroCount] += CountBits()(z);
        f[Feat::IsolatedCount] += CountBits()(iso);
        f[Feat::BorderIsolated] += CountBits()(iso & kBorder.word(i));
        f[Feat::BorderMines] += CountBits()(mines.word(i) & kBorder.word(i));
        f[Feat::CornerIsolated] += CountBits()(iso & kCorner.word(i));
    }

    const int allowance = (euler + f[Feat::IsolatedCount]) * 100 / kGates[gateIndex] * 100000;
    // 200% / 220% 档：仅凭前 5 项骨架 + 欧拉数 + 相邻对数即可先淘汰绝大部分废盘，免算数字大小。
    if (gateIndex >= 3) {
        const int slack = gateIndex == 3 ? kPreStage5Slack200 : kPreStage5Slack220;
        if (evalPreModel(kPreStage5, f, 5, euler, adjPairs) > allowance + slack) return false;
    }

    // 用 3×3 全加器一次算出所有数字 1（ones）、1/2（small）与 >=3（large）。
    std::fill(f + Feat::OneCount, f + Feat::IsolatedNotNearOne, 0);
    for (int i = 0; i < 4; ++i) {
        const BoardBits::Count3x3<Word> mineCnt = bits.count3x3Word(mines, i);
        const Word m = mines.word(i), z = zeros.word(i);
        const Word sm = ~(m | z | mineCnt.atLeast3());
        const Word one = sm & mineCnt.one;
        const Word large = ~(m | z | sm);
        small.word(i) = sm;
        ones.word(i) = one;
        f[Feat::OneCount] += CountBits()(one);
        f[Feat::LargeDigitCount] += CountBits()(large);
        f[Feat::IsolatedOneCount] += CountBits()(one & isolated.word(i));
        f[Feat::IsolatedLargeCount] += CountBits()(large & isolated.word(i));
    }
    // 160% ~ 190% 档：用前 9 项先淘汰一波，跳过较重的高收益 1 覆盖统计。
    if (gateIndex < 3) {
        if (evalPreModel(kPreStage9, f, 9, euler, adjPairs) > allowance + kPreStage9Slack[gateIndex])
            return false;
    }

    // 第二趟：统计孤立格是否被 1/2 覆盖，以及高收益数字 1（3×3 内含 >=3..6 个孤立格）的联合覆盖能力。
    std::fill(f + Feat::IsolatedNotNearOne, f + Feat::CoverByOne3, 0);
    Bits highYieldOnes[4];
    for (int i = 0; i < 4; ++i) {
        const Word nearOne = bits.expandWord(ones, i);
        const Word iso = isolated.word(i), m = mines.word(i);
        f[Feat::IsolatedNotNearOne] += CountBits()(iso & ~nearOne);
        f[Feat::IsolatedNotNearSmall] += CountBits()(iso & ~bits.expandWord(small, i));
        f[Feat::MinesNearIsolated] += CountBits()(m & bits.expandWord(isolated, i));
        f[Feat::MinesNotNearOne] += CountBits()(m & ~nearOne);

        const BoardBits::Count3x3<Word> isoCnt = bits.count3x3Word(isolated, i);
        const Word one = ones.word(i);
        highYieldOnes[0].word(i) = one & isoCnt.atLeast3();
        highYieldOnes[1].word(i) = one & isoCnt.atLeast4;
        highYieldOnes[2].word(i) = one & isoCnt.atLeast5();
        highYieldOnes[3].word(i) = one & isoCnt.atLeast6();
    }
    for (int k = 0; k < 4; ++k)
        f[Feat::CoverByOne3 + k] = (isolated & bits.expand(highYieldOnes[k])).popcount();

    return evalPreModel(kPreFull17, f, 17, euler, adjPairs) <= allowance + kPreFull17Slack[gateIndex];
}

// 思路：纯贪心可能在前几步选了次优双击点把好坑占死。
// 对已选集合 selected 里的每个双击中心逐个尝试“悔棋”：
//   1. 先撤销它得到 keep，重算剩余雷、剩余孤立格与精确连通块数；
//   2. 暂时禁用被撤销的中心 removed，强迫贪心挑出一个新的替代双击中心；
//   3. 若找到替代者，再把 removed 放回候选池（因为换了邻居后它有时值得补选），继续贪心至收敛；
//   4. 只要总击数严格变小，就接受替换并更新待检集合 todo。
template <class State, class Bits>
int Intermediate::localRepair(const State &board, Bits selected, Bits *chainAreas, int clicks, int goal) {
    const Bits &mines = board.mines, &zeros = board.zeros, &isolated = board.isolated;
    Bits todo = selected;
    while (todo.any() && clicks > goal) {
        Bits removed = todo.lowestBit();
        todo ^= removed;
        const Bits keep = selected ^ removed;
        const Bits keptArea = BoardBits().expand(keep);

        Workspace::GreedyState state(mines.without(keptArea), zeros | keep, isolated.without(keptArea));
        state.initScoresAndZeros(chainAreas, zeros | keep);
        state.candidates = state.candidates.without(mines | removed);

        int cost = keep.popcount() + (mines & keptArea).popcount() + state.groups + state.uncovered.popcount();
        int gain = state.selectBestCenter(chainAreas, false, false);
        const bool replaced = gain > 0;
        if (replaced) {
            cost -= gain;
            state.candidates |= removed;
            while ((gain = state.selectBestCenter(chainAreas, false, false)) > 0) cost -= gain;
        }
        if (cost < clicks) {
            clicks = cost;
            selected = replaced ? ~(state.candidates | mines | zeros) : keep;
            todo &= selected;
        }
    }
    return clicks;
}

template <class State, class Bits>
void Intermediate::fillResidualFeatures(const State &board, Bits selected, int bestClicks, int *f) {
    using Word = Workspace::Word;
    using Feat = Workspace::Feat;
    BoardBits bits;
    const Bits &mines = board.mines, &isolated = board.isolated, &small = board.small, &ones = board.ones;
    const Bits allCandidates = ~(board.zeros | mines);
    const Bits area = bits.expand(selected);
    const Bits left = isolated.without(area);
    const Bits unpaid = mines.without(area);
    const Bits nearby = bits.expand(left) & allCandidates;
    const Bits alreadyFlagged = ~bits.expand(unpaid);

    f[Feat::BestClicks] = bestClicks;
    f[Feat::SavedByGreedy] = f[Feat::ThreeBV] - bestClicks;
    f[Feat::BestUncovered] = left.popcount();
    f[Feat::BestUnpaidMines] = unpaid.popcount();
    f[Feat::BestSelectedCenters] = selected.popcount();
    f[Feat::UncoveredOnes] = (left & ones).popcount();
    f[Feat::UncoveredSmall] = (left & small).popcount();
    f[Feat::NearbyFlaggedCenters] = (nearby & alreadyFlagged).popcount();
    f[Feat::UncoveredFlagged] = (left & alreadyFlagged).popcount();
    f[Feat::NearbyInCoveredArea] = (nearby & area).popcount();
    f[Feat::NearbyOnes] = (nearby & ones).popcount();

    std::fill(f + Feat::PairFlagCheapCenters, f + Feat::RepairedClicks, 0);
    for (int i = 0; i < 4; ++i) {
        const BoardBits::Count3x3<Word> leftCnt = bits.count3x3Word(left, i);
        const BoardBits::Count3x3<Word> mineCnt = bits.count3x3Word(unpaid, i);
        const BoardBits::Count3x3<Word> selCnt = bits.count3x3Word(selected, i);
        const Word reachTwo = (leftCnt.two | leftCnt.atLeast4) & nearby.word(i);
        f[Feat::PairFlagCheapCenters] += CountBits()(reachTwo & ~(mineCnt.two | mineCnt.atLeast4));
        f[Feat::PairReachCenters] += CountBits()(reachTwo);
        f[Feat::UncoveredAdjPairs] += bits.adjacentPairsWord(left, i);
        f[Feat::MultiCoveredIsolated] += CountBits()(isolated.word(i) & (selCnt.two | selCnt.atLeast4));
    }
}

bool Intermediate::tryBoard(BoardDraw &draw, Ratio target, bool verifyDom, EffBoardResult &result) {
    using Bits = Workspace::Bits;
    using Feat = Workspace::Feat;
    using namespace board_weights::intermediate;

    // 近似筛选向下匹配校准档，实际达标判断始终使用原门槛。
    int gateIndex = 4;
    while (gateIndex && 100LL * target.numerator < 1LL * kGates[gateIndex] * target.denominator) --gateIndex;

    Workspace::Board board;
    draw.deal(board.mines);
    // 危险：仅在各阶段清零要累加的特征，其余直接赋值。首轮早退只写前五项。
    int f[Feat::kFeatureCount];
    if (!preScreen(board, gateIndex, f)) return false;
    Bits &mines = board.mines, &zeros = board.zeros, &isolated = board.isolated;

    Workspace &workspace = getWorkspace();
    Bits *initialAreas = workspace.initialAreas, *chainAreas = workspace.chainAreas;
    Workspace::GreedyState base(mines, zeros, isolated);
    base.initScoresAndZeros(initialAreas, zeros);
    if (!base.groups) return false;

    const int threeBV = f[Feat::ThreeBV] = base.groups + f[Feat::IsolatedCount];
    f[Feat::ZeroRegions] = base.groups;

    // 近似筛选按校准档 goal 评估，直接签发与精确 DOM 始终按实际预算 budget 判定。
    const int goal = 100 * threeBV / kGates[gateIndex];
    const int budget = Scoring().budget(threeBV, target);
    int bestClicks = threeBV;
    Bits bestSelected;

    auto finish = [&]() {
        if (bestClicks > budget) {
            if (!verifyDom) return false;
            // 危险：只在送 DOM 前逐字写入有效零区，省去逐盘清零及逐格编号。
            std::uint64_t openings[64 * 4];
            for (int j = 0; j < base.groups; ++j)
                for (int w = 0; w < 4; ++w) openings[4 * j + w] = initialAreas[j].word(w) & zeros.word(w);
            ++result.domCalls;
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
        largest.forEachSetBit([&](int cell) { result.opening.push_back(cell); });
        result.threeBV = threeBV;
        return true;
    };

    // 后筛线性模型：首项为截距，其余依次对应 Feature 0..n-1。
    auto evalPostModel = [](const int *weights, const int *f, int n) {
        int sum = weights[0];
        for (int i = 0; i < n; ++i) sum += weights[i + 1] * f[i];
        return sum;
    };

    // 单向贪心：先只选严格省击的中心，再放行收益为 0 的中心帮忙搭桥连接区域。
    auto runGreedy = [&](bool reverse, int baseFeatIndex) {
        Workspace::GreedyState state = base;
        std::copy_n(initialAreas, base.groups, chainAreas);

        int clicks = threeBV, gain = 0, moves = 0;
        while ((gain = state.selectBestCenter(chainAreas, reverse, false)) > 0) {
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
        f[baseFeatIndex + 6] = (BoardBits().expand(neutral) & state.uncovered).popcount();
        if (clicks < bestClicks) {
            bestSelected = base.candidates ^ state.candidates;
            bestClicks = clicks;
        }
        while ((gain = state.selectBestCenter(chainAreas, reverse, true)) >= 0) clicks -= gain;
        f[baseFeatIndex + 7] = clicks;
        if (clicks < bestClicks) {
            bestSelected = base.candidates ^ state.candidates;
            bestClicks = clicks;
        }
    };

    // 正序贪心 -> 若未打通且回归判断无希望，直接跳过逆序贪心与后续阶段。
    runGreedy(false, Feat::FwdClicks);
    if (bestClicks <= budget) return finish();
    if (bestClicks > goal &&
        (f[Feat::FwdFinalClicks] - goal) * 10000 - evalPostModel(kPostAfterForward, f, 27) >
            kPostForwardCut[gateIndex])
        return false;

    // 逆序贪心 -> 若未打通，提取残余特征判断是否值得跑局部悔棋替换。
    runGreedy(true, Feat::RevClicks);
    if (bestClicks <= budget) return finish();

    fillResidualFeatures(board, bestSelected, bestClicks, f);
    if (bestClicks > goal &&
        (bestClicks - goal) * 10000 - evalPostModel(kPostAfterBoth, f, 50) > kPostBothCut[gateIndex])
        return false;

    bestClicks = localRepair(board, bestSelected, chainAreas, bestClicks, budget);
    if (bestClicks > budget && !verifyDom) return false;
    f[Feat::RepairedClicks] = bestClicks;
    const int gap = bestClicks - goal;
    if (gap <= 0) return finish();

    if (gateIndex == 2 || gateIndex == 4) {
        const int cut = gateIndex == 2 ? kPostRepairCut190 : kPostRepairCut220;
        if (gap * 10000 - evalPostModel(kPostAfterRepair, f, 51) > cut) return false;
    } else {
        const int cutoff = gateIndex == 0 ? kPostByGapCut160 : gateIndex == 1 ? kPostByGapCut180 : kPostByGapCut200;
        if (gap > 6 || evalPostModel(kPostByGap[gap - 1], f, 51) < cutoff) return false;
    }
    return finish();
}

} // 命名空间 mss::thrp
