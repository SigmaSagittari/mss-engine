#include "algo/zini_engine/board_gen/expert.h"

#include <algorithm>
#include <bit>
#include <numeric>

#include "algo/zini_engine/base/three_bv.h"
#include "algo/zini_engine/board_gen/astras_zini.h"
#include "algo/zini_engine/board_gen/board_draw.h"
#include "algo/zini_engine/board_gen/eff_board_weights.h"
#include "algo/zini_engine/dom/dom_solver.h"

namespace mss::zini {

bool Expert::screen(const unsigned *mines, Ratio target) {
    BoardBits bits;
    using enum EffBoardWeights::Expert::Feature;

    int f[kFeatureCount]{};
    // 危险：各行先写满再供下一趟读取。最后一趟只读第二趟写满的四组 highYield。
    unsigned zeros[16], isolated[16], ones[16], small[16], highYield[4][16];
    for (int y = 0; y < 16; ++y)
        zeros[y] = BoardBits::kRowMask ^ bits.expandRow(mines, y);

    // 第一趟：逐行算孤立数字、贴边统计以及 3×3 全加器求数字 1 / 2 / >=3。
    for (int y = 0; y < 16; ++y) {
        const unsigned border = (y == 0 || y == 15) ? BoardBits::kRowMask : BoardBits::kSideMask;
        isolated[y] = BoardBits::kRowMask ^ (mines[y] | bits.expandRow(zeros, y));
        const BoardBits::Count3x3<unsigned> mineCnt = bits.count3x3Row(mines, y);
        const unsigned large = mineCnt.atLeast3() & ~mines[y] & BoardBits::kRowMask;
        small[y] = BoardBits::kRowMask ^ (mines[y] | zeros[y] | large);
        ones[y] = small[y] & mineCnt.one;

        f[ZeroCount] += std::popcount(zeros[y]);
        f[IsolatedCount] += std::popcount(isolated[y]);
        f[BorderIsolated] += std::popcount(isolated[y] & border);
        f[BorderMines] += std::popcount(mines[y] & border);
        f[SideMines] += std::popcount(mines[y] & BoardBits::kSideMask);
        f[OneCount] += std::popcount(ones[y]);
        f[LargeDigitCount] += std::popcount(large);
        f[IsolatedOneCount] += std::popcount(isolated[y] & ones[y]);
        f[IsolatedLargeCount] += std::popcount(isolated[y] & large);
    }

    // 第二趟：统计双击覆盖潜力（高收益数字 1、2）与零区欧拉数（零 BFS 近似连通块数）。
    for (int y = 0; y < 16; ++y) {
        const unsigned nearOne = bits.expandRow(ones, y);
        f[IsolatedNotNearOne] += std::popcount(isolated[y] & ~nearOne);
        f[IsolatedNotNearSmall] += std::popcount(isolated[y] & ~bits.expandRow(small, y));
        f[MinesNearIsolated] += std::popcount(mines[y] & bits.expandRow(isolated, y));
        f[MinesNotNearOne] += std::popcount(mines[y] & ~nearOne);

        const BoardBits::Count3x3<unsigned> isoCnt = bits.count3x3Row(isolated, y);
        highYield[0][y] = ones[y] & isoCnt.atLeast3();
        highYield[1][y] = ones[y] & isoCnt.atLeast4;
        highYield[2][y] = ones[y] & isoCnt.atLeast5();
        highYield[3][y] = ones[y] & isoCnt.atLeast6();
        f[HighYieldOnes6] += std::popcount(highYield[3][y]);
        f[HighYieldTwos4] += std::popcount((small[y] ^ ones[y]) & isoCnt.atLeast4);

        // 零区欧拉示性数：新启零段 +1，与上一行右上角孤立斜向相接 -1。
        const unsigned above = y ? zeros[y - 1] : 0u;
        f[EulerZeros] += std::popcount(zeros[y] & ~(above | (above << 1) | (zeros[y] << 1)))
                       - std::popcount(zeros[y] & (above >> 1) & ~above);
    }

    for (int k = 0; k < 4; ++k)
        for (int y = 0; y < 16; ++y)
            f[CoverByOne3 + k] += std::popcount(isolated[y] & bits.expandRow(highYield[k], y));

    const int *weights = EffBoardWeights::Expert::kPreWeights;
    const int score = std::inner_product(f, f + kFeatureCount, weights, weights[kFeatureCount]);
    const int band = (target >= Ratio(14, 10)) + (target >= Ratio(15, 10)) + (target >= Ratio(16, 10))
                   + (target >= Ratio(17, 10)) + (target >= Ratio(18, 10)) + (target >= Ratio(185, 100));
    return score >= EffBoardWeights::Expert::kPreMinScore[band];
}

bool Expert::tryBoard(BoardDraw &draw, Ratio target, bool verifyDom, EffBoardResult &result, long long &domCalls) {
    // 危险：deal 先清空 16 行再布雷，不在这里重复清零。
    unsigned mines[16];
    draw.deal(mines);
    if (!screen(mines, target)) return false;

    // 高门槛的真盘更容易需要多次替换才能省下一击，给精确复核再留一击。
    const int extraClicks = verifyDom ? 2 + (target > Ratio(17, 10)) : 0;
    const Astras_zini::Result scan = Astras_zini().solve(30, {mines, 16}, target, extraClicks);
    if (scan.clicks - scan.budget > extraClicks) return false;

    Grid<char> &candidate = result.mines;
    if (candidate.rows() != 16 || candidate.cols() != 30) candidate.resize(16, 30, 0);
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 30; ++x) candidate[y][x] = (char)((mines[y] >> x) & 1);

    result.dom = -1;
    auto verify = [&] {
        ++domCalls;
        result.dom = Dom().minimum(candidate, scan.budget);
        return result.dom >= 0;
    };
    if (scan.clicks > scan.budget && !verify()) return false;
    ThreeBV().largestOpening(candidate, result.opening);
    if (verifyDom && !result.opening.size && result.dom < 0 && !verify()) return false;
    result.seed = draw.seed;
    result.threeBV = scan.threeBV;
    return true;
}

} // 命名空间 mss::zini
