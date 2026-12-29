#include "algo/thrp_engine/board_gen/beginner.h"

#include <algorithm>

#include "algo/thrp_engine/base/scoring.h"
#include "algo/thrp_engine/board_gen/board_bits.h"
#include "algo/thrp_engine/board_gen/eff_board_weights.h"
#include "algo/thrp_engine/dom/dom_solver.h"

// ============================================================================
// 初级 9×9 / 10 雷 效率盘生成器
//
// 筛选漏斗（由快到慢，所有近似步骤只负责淘汰，放行必须严格达标）：
//   1. [严格零漏] 300% 孤立数字数早退（全枚举证明全宇宙 2,216 张 300% 盘孤立格只可能是 17 或 26）
//   2. [严格零漏] 精确零区泛洪求 3BV -> 查全枚举最小 DOM 表 kMinDomBy3BV[bv]
//   3. [近似预筛] 19 项双字位图线性回归估击数（eff_board_weights.h）
//   4. [严格上界] 双向位图贪心（实时合并双击链）：若 clicks <= budget 直接签发，免调 DOM
//   5. [精确终验] 未直接打通时，先按预筛+贪心差击数截断废盘，余者展开 9×9 Grid 交 Dom::minimum 盖章
//
// 注：初级只有 81 格，展开 Grid 和调用 Dom::minimum 极轻，故无需像中级那样在 Dom 内另开位图入口。
// ============================================================================

namespace mss::thrp {

struct Beginner::Workspace {
    using Bits = board_bits::Bits9;

    // 预计算每个格子的单格位图和 3×3 邻域位图，供双向贪心快速查表。
    struct Table {
        Bits cell[81], area[81];

        constexpr Table() {
            for (int i = 0; i < 81; ++i) {
                cell[i].set(i);
                area[i] = board_bits::grid9::expand(cell[i]);
            }
        }
    };

    // 鸽笼原理：9×9 棋盘可划分成 ceil(9/2)^2 = 25 个互不重叠的 2×2 小块，
    // 同一 2×2 块内的任意两格必然八连通，因此全盘最多只有 25 个独立零区。
    Bits areas[25], largest;
    int groups = 0;

    explicit Workspace(Bits zeros) {
        while (zeros.any()) {
            Bits halo;
            Bits region = board_bits::floodOne(zeros, halo, board_bits::grid9::expand);
            areas[groups++] = halo;
            if (region.popcount() > largest.popcount()) largest = region;
        }
    }

    // 使用离线线性回归权重（eff_board_weights.h）估计最小总击数（单位：千分之一击）。
    int estimateClicksMilli(Bits mines, Bits zeros, Bits digits, Bits isolated, int bv) const {
        using namespace board_bits::grid9;
        const auto &w = board_weights::beginner::kLinear;
        const auto mineCount = count3x3(mines);
        const auto isoCount = count3x3(isolated);
        const Bits small = digits.without(mineCount.atLeast3());
        const Bits ones = small & mineCount.one;
        const Bits nearOne = expand(ones);
        const Bits nearIso = expand(isolated);
        const int adjPairs = (isolated & shiftEast(isolated)).popcount()
                           + (isolated & shiftSouth(isolated)).popcount();

        int cost = w.intercept + w.bv * bv
                 + w.zeroCount * zeros.popcount()
                 + w.zeroRegions * groups
                 + w.borderMines * (mines & kBorder).popcount()
                 + w.borderIsolated * (isolated & kBorder).popcount()
                 + w.isolatedAdjPairs * adjPairs
                 + w.ones * ones.popcount()
                 + w.isolatedOnes * (ones & isolated).popcount()
                 + w.isolatedNotNearOne * isolated.without(nearOne).popcount()
                 + w.isolatedNotNearSmall * isolated.without(expand(small)).popcount()
                 + w.minesNearIsolated * (mines & nearIso).popcount()
                 + w.minesNotNearOne * mines.without(nearOne).popcount()
                 + w.isolatedLarge * isolated.without(small).popcount();

        // 统计周围 3×3 至少含 k=3..7 个孤立数字的高收益数字 1，它们联合能覆盖多少孤立数字。
        auto coveredByOnes = [&](Bits qualify) {
            return (expand(ones & qualify) & isolated).popcount();
        };
        cost += w.coverByOne3 * coveredByOnes(isoCount.atLeast3());
        cost += w.coverByOne4 * coveredByOnes(isoCount.atLeast4);
        cost += w.coverByOne5 * coveredByOnes(isoCount.atLeast5());
        cost += w.coverByOne6 * coveredByOnes(isoCount.atLeast6());
        cost += w.coverByOne7 * coveredByOnes(isoCount.atLeast7());
        return cost;
    }

    // 实时合并双击链的合法击数上界贪心：
    // 任选双击中心集合 S，总击数合法上界 = |S| + |M∩D(S)| + |I\D(S)| + K(Z∪S)，
    // 其中 K(Z∪S) 为零格与双击中心组成的八连通块数——每条完整双击链只需 1 次左键启动。
    // 每新选一个中心 c，净省击数 = 新覆盖孤立格数 - 新插旗数 - 2 + 接触到的已有连通块数：
    //   - 减 2：自身双击 1 击 + 假设独自新开一个连通块 1 击；
    //   - 加接触到的已有块数：若能连上 k 个已有块（含零区或旧双击链），则把它们合并为一整条链，省回 k 次启动击。
    int greedyClicks(Bits isolated, Bits unpaidMines, Bits digits, int clicks, int budget, bool reverse) const {
        static constexpr Table table;
        Bits chains[25];
        int chainCount = groups;
        std::copy_n(areas, chainCount, chains);

        while (clicks > budget) {
            int bestGain = -1, bestCell = -1;
            digits.forEachSetBit([&](int cell) {
                const Bits area = table.area[cell];
                int gain = (area & isolated).popcount() - (area & unpaidMines).popcount() - 2;
                for (int j = 0; j < chainCount; ++j)
                    gain += (chains[j] & table.cell[cell]).any();
                if (gain > bestGain || (reverse && gain == bestGain && gain >= 0)) {
                    bestGain = gain;
                    bestCell = cell;
                }
            });
            if (bestCell < 0) break;

            clicks -= bestGain;
            const Bits point = table.cell[bestCell];
            Bits merged = table.area[bestCell];
            isolated = isolated.without(merged);
            unpaidMines = unpaidMines.without(merged);
            digits = digits.without(point);
            // 把所有接触该中心的旧链合并为一条新链，保证整条链永远只计 1 次启动费。
            for (int j = chainCount - 1; j >= 0; --j) {
                if (!(chains[j] & point).any()) continue;
                merged |= chains[j];
                chains[j] = chains[--chainCount];
            }
            chains[chainCount++] = merged;
        }
        return clicks;
    }
};

bool Beginner::solve(const Board &board, const EffBoardGen::Config &config, EffBoardGen::Result &result) {
    using Bits = Workspace::Bits;
    using namespace board_bits::grid9;
    using namespace board_weights::beginner;

    Bits mines = load(board.mines);
    const Bits zeros = kAll.without(expand(mines));
    const Bits isolated = kAll.without(mines | expand(zeros));
    const int isolatedCount = isolated.popcount();

    // 全枚举证明：300% 的全部 2,216 张盘均恰好只有一个零区，且孤立数字数只可能是 17 或 26。
    if (config.target >= Ratio(3, 1) && isolatedCount != 17 && isolatedCount != 26) return false;

    Workspace work(zeros);
    const int bv = work.groups + isolatedCount;
    const int budget = Scoring().budget(bv, config.target);
    if (budget < kMinDomBy3BV[bv]) return false;

    // 自定义门槛向下匹配最近校准档做预筛，最终直接签发与精确 DOM 始终按实际 budget 判定。
    const Ratio target = config.target;
    const int gate = target >= Ratio(27, 10) ? 270
                   : target >= Ratio(5, 2)   ? 250
                   : target >= Ratio(23, 10) ? 230
                   : target >= Ratio(2, 1)   ? 200
                                             : 0;
    const Bits digits = kAll.without(mines | zeros);
    const int goal = gate ? 100 * bv / gate : budget;
    const int estGap = gate ? work.estimateClicksMilli(mines, zeros, digits, isolated, bv) - 1000 * goal : 0;
    if (estGap > (gate >= 230 ? kLinear.preCutHigh : kLinear.preCutLow)) return false;

    int clicks = work.greedyClicks(isolated, mines, digits, bv, budget, false);
    if (clicks > budget) clicks = std::min(clicks, work.greedyClicks(isolated, mines, digits, bv, budget, true));
    if (clicks > budget) {
        if (!config.extraClicks) return false;
        const int verifyCut = gate >= 230 ? kLinear.verifyCutHigh : kLinear.verifyCutLow;
        if (gate && clicks > goal && estGap + kLinear.verifyGapSlope * (clicks - goal) > verifyCut) return false;
    }

    result.mines.resize(9, 9, 0);
    mines.forEachSetBit([&](int cell) { result.mines[0][cell] = 1; });
    if (clicks > budget) {
        ++result.domCalls;
        result.dom = Dom().minimum(result.mines, budget);
        if (result.dom < 0) return false;
    }
    result.threeBV = bv;
    work.largest.forEachSetBit([&](int cell) { result.opening.push_back(cell); });
    result.found = true;
    return true;
}

} // 命名空间 mss::thrp
