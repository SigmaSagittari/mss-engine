#include "algo/thrp_engine/board_gen/expert.h"

#include <algorithm>
#include <bit>
#include <numeric>

#include "algo/thrp_engine/board_gen/board_draw.h"
#include "algo/thrp_engine/board_gen/board_estimate.h"
#include "algo/thrp_engine/board_gen/eff_board_weights.h"
#include "algo/thrp_engine/dom/dom_solver.h"

namespace mss::thrp {

struct Expert::Workspace {
    struct Board {
        // 危险：不清零整盘。deal 覆写雷位，screen 覆写零格、孤立数字、特征及档位。
        unsigned mines[16], zeros[16], isolated[16];
        int features[board_weights::expert::Feature::kFeatureCount], band;
        // 危险：scan 只写入最佳方向选中的中心。improve 只访问前 count 个。
        unsigned short centres[480];
        int count;
    };
};

template <class Board>
bool Expert::screen(Board &board, Ratio target) {
    BoardBits bits;
    constexpr unsigned kRowMask = BoardBits::kRowMask, kSideMask = BoardBits::kSideMask;
    using namespace board_weights::expert;
    using Feat = Feature;

    const unsigned *mines = board.mines;
    unsigned *zeros = board.zeros;
    unsigned *isolated = board.isolated;
    int *f = board.features;
    std::fill_n(f, Feat::kFeatureCount, 0);

    unsigned ones[16], small[16], highYield[4][16];
    for (int y = 0; y < 16; ++y)
        zeros[y] = kRowMask ^ bits.expandRow(mines, y);

    // 第一趟：逐行算孤立数字、贴边统计以及 3×3 全加器求数字 1 / 2 / >=3。
    for (int y = 0; y < 16; ++y) {
        const unsigned border = (y == 0 || y == 15) ? kRowMask : kSideMask;
        isolated[y] = kRowMask ^ (mines[y] | bits.expandRow(zeros, y));
        const BoardBits::Count3x3<unsigned> mineCnt = bits.count3x3Row(mines, y);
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
        const unsigned nearOne = bits.expandRow(ones, y);
        f[Feat::IsolatedNotNearOne] += std::popcount(isolated[y] & ~nearOne);
        f[Feat::IsolatedNotNearSmall] += std::popcount(isolated[y] & ~bits.expandRow(small, y));
        f[Feat::MinesNearIsolated] += std::popcount(mines[y] & bits.expandRow(isolated, y));
        f[Feat::MinesNotNearOne] += std::popcount(mines[y] & ~nearOne);

        const BoardBits::Count3x3<unsigned> isoCnt = bits.count3x3Row(isolated, y);
        highYield[0][y] = ones[y] & isoCnt.atLeast3();
        highYield[1][y] = ones[y] & isoCnt.atLeast4;
        highYield[2][y] = ones[y] & isoCnt.atLeast5();
        highYield[3][y] = ones[y] & isoCnt.atLeast6();
        f[Feat::HighYieldOnes6] += std::popcount(highYield[3][y]);
        f[Feat::HighYieldTwos4] += std::popcount((small[y] ^ ones[y]) & isoCnt.atLeast4);

        // 零区欧拉示性数：新启零段 +1，与上一行右上角孤立斜向相接 -1。
        const unsigned above = y ? zeros[y - 1] : 0u;
        f[Feat::EulerZeros] += std::popcount(zeros[y] & ~(bits.spreadRow(above) | (zeros[y] << 1)))
                             - std::popcount(zeros[y] & (above >> 1) & ~above);
    }

    for (int k = 0; k < 4; ++k)
        for (int y = 0; y < 16; ++y)
            f[Feat::CoverByOne3 + k] += std::popcount(isolated[y] & bits.expandRow(highYield[k], y));

    board.band = (target >= Ratio(14, 10)) + (target >= Ratio(15, 10)) + (target >= Ratio(16, 10));
    const int score = std::inner_product(f, f + Feat::kFeatureCount, kPreWeights, kPreWeights[Feat::kFeatureCount]);
    return score >= kPreMinScore[board.band];
}

bool Expert::tryBoard(BoardDraw &draw, Ratio target, bool verifyDom, EffBoardResult &result) {
    using namespace board_weights::expert;
    Workspace::Board board;
    draw.deal(board.mines);
    if (!screen(board, target)) return false;
    Grid<char> &candidate = result.mines;
    if (candidate.rows() != 16 || candidate.cols() != 30) candidate.resize(16, 30, 0);
    for (int i = 0; i < 16; ++i)
        for (int j = 0; j < 30; ++j) candidate[i][j] = (board.mines[i] >> j) & 1;

    // 九击余量也用于局部改进，关闭 DOM 时仍须保留。
    BoardEstimate::Scan scan;
    if (!BoardEstimate().scan(candidate, target, 9, false, {board.centres, 480}, scan, result.opening)) return false;
    if (scan.best > scan.budget) {
        board.count = scan.centreCount;
        int initial;
        const int improved = improve(board, scan.budget, initial);
        if (improved > scan.budget) {
            if (!verifyDom) return false;
            const int clicks[] = {scan.threeBV, scan.first, scan.best, scan.sum, initial, improved};
            int saving = std::inner_product(board.features, board.features + Feature::kFeatureCount, kPostWeights,
                                            kPostWeights[Feature::kFeatureCount + 6]);
            saving = std::inner_product(clicks, clicks + 6, kPostWeights + Feature::kFeatureCount, saving);
            const int limit = scan.threeBV * 10 / (13 + board.band) + 4 + board.band;
            if ((improved - limit) * 10000 > saving) return false;
            ++result.domCalls;
            result.dom = Dom().minimum(candidate, scan.budget);
            if (result.dom < 0) return false;
        }
    }
    result.threeBV = scan.threeBV;
    return true;
}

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
template <class Board>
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
