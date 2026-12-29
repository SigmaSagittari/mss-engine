#include "algo/thrp_engine/board_gen/expert.h"

#include <algorithm>
#include <bit>
#include <numeric>

#include "algo/thrp_engine/board_gen/board_bits.h"
#include "algo/thrp_engine/board_gen/eff_board_weights.h"

// ============================================================================
// 高级 16×30 / 99 雷 效率盘生成器
//
// 为什么与中级画风不同？
//   高级单盘 480 格（宽 30 列），无法塞进 4×uint64，但每行刚好装进 1 个 uint32_t。
//   且高级常用门槛（130% ~ 160%）相对容易，采用极简洁的混合路线收益最高：
//   1. [近似预筛] screen()：在 16 个 uint32_t 行位图上算 20 项特征，直接淘汰大部分废盘，跳过展开 Grid；
//   2. [通用模拟] 外层 eff_board_gen 展开 Grid<char> 复用原有 1way / 8way 模拟并记下最优双击中心集合；
//   3. [局部改进 + 后筛] refine()：对 8way 没打通的候选，在 18×32 哨兵数组上做 3 轮局部移动/增删双击中心
//      （同时实时按连通块合并双击链）：打通 budget 直接签发，未打通则由线性裁判决定是否送 Dom::minimum。
// ============================================================================

namespace mss::thrp {

bool Expert::screen(Board &board, Ratio target) {
    using namespace board_bits::grid30;
    using namespace board_weights::expert;
    using Feat = Feature;

    const unsigned *mines = board.mines;
    unsigned *zeros = board.zeros;
    unsigned *isolated = board.isolated;
    int *f = board.features;
    std::fill_n(f, Feat::kFeatureCount, 0);

    unsigned ones[16], small[16], highYield[4][16];
    for (int y = 0; y < 16; ++y)
        zeros[y] = kRowMask ^ expandRow(mines, y);

    // 第一趟：逐行算孤立数字、贴边统计以及 3×3 全加器求数字 1 / 2 / >=3。
    for (int y = 0; y < 16; ++y) {
        const unsigned border = (y == 0 || y == 15) ? kRowMask : kSideMask;
        isolated[y] = kRowMask ^ (mines[y] | expandRow(zeros, y));
        const auto mineCnt = count3x3Row(mines, y);
        const unsigned large = mineCnt.atLeast3() & ~mines[y] & kRowMask;
        small[y] = kRowMask ^ (mines[y] | zeros[y] | large);
        ones[y] = small[y] & mineCnt.one;

        f[Feat::ZeroCount] += std::popcount(zeros[y]);
        f[Feat::IsolatedCount] += std::popcount(isolated[y]);
        f[Feat::BorderIsolated] += std::popcount(isolated[y] & border);
        f[Feat::BorderMines] += std::popcount(mines[y] & border);
        f[Feat::SideMines] += std::popcount(mines[y] & kSideMask);
        f[Feat::OneCount] += std::popcount(ones[y]);
        f[Feat::LargeDigitCount] += std::popcount(large);
        f[Feat::IsolatedOneCount] += std::popcount(isolated[y] & ones[y]);
        f[Feat::IsolatedLargeCount] += std::popcount(isolated[y] & large);
    }

    // 第二趟：统计双击覆盖潜力（高收益数字 1、2）与零区欧拉数（零 BFS 近似连通块数）。
    for (int y = 0; y < 16; ++y) {
        const unsigned nearOne = expandRow(ones, y);
        f[Feat::IsolatedNotNearOne] += std::popcount(isolated[y] & ~nearOne);
        f[Feat::IsolatedNotNearSmall] += std::popcount(isolated[y] & ~expandRow(small, y));
        f[Feat::MinesNearIsolated] += std::popcount(mines[y] & expandRow(isolated, y));
        f[Feat::MinesNotNearOne] += std::popcount(mines[y] & ~nearOne);

        const auto isoCnt = count3x3Row(isolated, y);
        highYield[0][y] = ones[y] & isoCnt.atLeast3();
        highYield[1][y] = ones[y] & isoCnt.atLeast4;
        highYield[2][y] = ones[y] & isoCnt.atLeast5();
        highYield[3][y] = ones[y] & isoCnt.atLeast6();
        f[Feat::HighYieldOnes6] += std::popcount(highYield[3][y]);
        f[Feat::HighYieldTwos4] += std::popcount((small[y] ^ ones[y]) & isoCnt.atLeast4);

        // 零区欧拉示性数：新启零段 +1，与上一行右上角孤立斜向相接 -1。
        const unsigned above = y ? zeros[y - 1] : 0u;
        f[Feat::EulerZeros] += std::popcount(zeros[y] & ~(spreadRow(above) | (zeros[y] << 1)))
                             - std::popcount(zeros[y] & (above >> 1) & ~above);
    }

    for (int k = 0; k < 4; ++k)
        for (int y = 0; y < 16; ++y)
            f[Feat::CoverByOne3 + k] += std::popcount(isolated[y] & expandRow(highYield[k], y));

    board.band = (target >= Ratio(14, 10)) + (target >= Ratio(15, 10)) + (target >= Ratio(16, 10));
    const int score = std::inner_product(f, f + Feat::kFeatureCount, kPreWeights, kPreWeights[20]);
    return score >= kPreMinScore[board.band];
}

Expert::Decision Expert::refine(Board &board, int threeBV, int first, int best, int sum, int budget) {
    using namespace board_weights::expert;

    int initial = 0;
    const int improved = improve(board, budget, initial);
    if (improved <= budget) return Decision::Accept;

    const int clicks[] = {threeBV, first, best, sum, initial, improved};
    int saving = std::inner_product(board.features, board.features + Feature::kFeatureCount, kPostWeights, kPostWeights[26]);
    saving = std::inner_product(clicks, clicks + 6, kPostWeights + Feature::kFeatureCount, saving);
    const int limit = threeBV * 10 / (13 + board.band) + 4 + board.band;
    return (improved - limit) * 10000 > saving ? Decision::Reject : Decision::Verify;
}

// ----------------------------------------------------------------------------
// 局部移动/增删双击中心（improve）
//
// 输入：8way 最优方向选出的双击中心集合（board.centres[0..count-1]）。
// 内存技巧：把 16×30 棋盘放进 18×32 的数组正中（四周补一圈恒为 0 的哨兵），
//   格 (y, x) 对应下标 pos = 33 + y * 32 + x，八邻域偏移恒为 {-33,-32,-31,-1,1,31,32,33}，
//   彻底省去所有越界判断。
// 迭代：最多 3 轮：
//   - 依次试着把每个已选中心撤销，比较「直接删掉 / 留原位 / 挪到 8 邻域某数字格」的局部收益；
//   - 第 2 轮（pass == 1）允许收益打平时挪动中心，用来跳出局部平局陷阱；
//   - 每轮末尾扫一遍全盘补选净收益 > 0 的遗漏中心，并用精确 BFS 重算严格合法总击数上界。
// ----------------------------------------------------------------------------
int Expert::improve(Board &board, int budget, int &initial) {
    constexpr int kPaddedSize = 18 * 32;
    constexpr int kOffsets[] = {-33, -32, -31, -1, 1, 31, 32, 33, 0};
    unsigned char active[kPaddedSize] = {};   // 1 表示该格属于零格或已选双击中心
    unsigned char coverage[kPaddedSize] = {}; // 该格被多少个已选双击中心的 3×3 闭邻域覆盖
    unsigned char digit[kPaddedSize] = {};    // 1 表示该格是非零安全数字（合法双击中心候选）
    signed char weight[kPaddedSize] = {};     // +1 = 孤立数字（覆盖省 1 击），-1 = 雷（覆盖需插 1 旗），0 = 零/边缘数字

    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 30; ++x) {
            const int pos = 33 + y * 32 + x;
            const unsigned bit = 1u << x;
            active[pos] = (board.zeros[y] & bit) != 0;
            digit[pos] = !((board.zeros[y] | board.mines[y]) & bit);
            weight[pos] = (board.mines[y] & bit) ? -1 : (board.isolated[y] & bit) != 0;
        }
    }

    auto toggleCenter = [&](int pos, int delta) {
        active[pos] = delta > 0;
        for (int d : kOffsets) coverage[pos + d] += delta;
    };

    // 精确计算当前中心集合的严格合法总击数上界：
    //   双击中心数 + 需插旗数 + 未覆盖孤立格数 + active 八连通块数（每条双击链只计 1 次左键启动）。
    auto exactUpperBound = [&]() {
        unsigned char seen[kPaddedSize] = {};
        int clicks = 0, queue[480];
        for (int pos = 33; pos <= 542; ++pos) {
            clicks += (active[pos] && digit[pos]) + (weight[pos] > 0 && !coverage[pos]) + (weight[pos] < 0 && coverage[pos]);
            if (!active[pos] || seen[pos]) continue;
            ++clicks;
            int end = 1;
            queue[0] = pos;
            seen[pos] = 1;
            for (int i = 0; i < end; ++i) {
                for (int j = 0; j < 8; ++j) {
                    const int next = queue[i] + kOffsets[j];
                    if (!active[next] || seen[next]) continue;
                    seen[next] = 1;
                    queue[end++] = next;
                }
            }
        }
        return clicks;
    };

    // 局部欧拉示性数变化近似加入一格时连通块数的增减（仅用于快速挑移动方向，每轮末会重算精确上界）：
    // 把每个活跃格看成闭单位正方形，新增一格时：
    //   - 4 条边中有多少条没贴着旧格 -> 新增边/消失交边；
    //   - 4 个角中有多少个属于孤立角点 -> corners；
    //   - deltaGroups = corners - left - right - up - down + 1（无孔时精确等于连通块增量）。
    auto localGain = [&](int pos) {
        const unsigned char *a = active + pos;
        const int left = !a[-1], right = !a[1], up = !a[-32], down = !a[32];
        const int corners = left * (up * !a[-33] + down * !a[31]) + right * (up * !a[-31] + down * !a[33]);
        const int deltaGroups = corners - left - right - up - down + 1;
        int saved = -1 - deltaGroups;
        for (int d : kOffsets) saved += weight[pos + d] * !coverage[pos + d];
        return saved;
    };

    for (int i = 0; i < board.count; ++i) {
        const int pos = board.centres[i];
        board.centres[i] = 33 + pos + 2 * (pos / 30);
        toggleCenter(board.centres[i], 1);
    }

    initial = exactUpperBound();
    int best = initial;
    for (int pass = 0; pass < 3 && best > budget; ++pass) {
        bool changed = false;
        for (int i = 0; i < board.count; ++i) {
            const int pos = board.centres[i];
            if (!pos) continue;
            toggleCenter(pos, -1);
            int score = localGain(pos), targetPos = pos;
            if (score < 0) {
                score = 0;
                targetPos = 0;
            }
            for (int j = 0; j < 8; ++j) {
                const int next = pos + kOffsets[j];
                if (!digit[next] || active[next]) continue;
                const int value = localGain(next);
                if (value > score || (pass == 1 && value == score && targetPos == pos)) {
                    score = value;
                    targetPos = next;
                }
            }
            if (targetPos) toggleCenter(targetPos, 1);
            board.centres[i] = targetPos;
            changed |= targetPos != pos;
        }
        for (int pos = 33; pos <= 542; ++pos) {
            if (!digit[pos] || active[pos] || localGain(pos) <= 0) continue;
            toggleCenter(pos, 1);
            changed = true;
        }
        if (changed) best = std::min(best, exactUpperBound());
    }
    return best;
}

} // 命名空间 mss::thrp
