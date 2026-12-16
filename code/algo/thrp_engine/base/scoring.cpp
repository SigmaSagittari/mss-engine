#include "algo/thrp_engine/base/scoring.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <limits>
#include <numeric>

#include "core/assert.h"
#include "core/datastructure/bit_mask.h"
#include "core/datastructure/span.h"

namespace mss::thrp {

struct Scoring::Workspace {
    struct Row {
        int first, last, limit;
        unsigned long long low;
        std::uint32_t high, extra;
    };
};

// Ceff 难度低于 8 的雷数上限，按短边 4 到 22 排列。长边从 first 起每增一格，
// low、high 的对应位表示上限增加一雷，extra 在同一位置再加一雷。
bool Scoring::belowEight(int height, int width, int mines) const {
    static constexpr Workspace::Row rows[] = {
        {10, 100, 14, 0x0410842224aaaddbULL, 0x00808101, 0x00}, {8, 100, 14, 0x4422111124a6bbdfULL, 0x04108210, 0x00},
        {7, 85, 14, 0x2212222292aaddffULL, 0x00000221, 0x04},   {7, 73, 16, 0x444892492955bbffULL, 0x00000000, 0x08},
        {8, 64, 18, 0x009249294aaadeffULL, 0x00000000, 0x11},   {9, 56, 21, 0x000014a95355b7ffULL, 0x00000000, 0x01},
        {10, 51, 24, 0x00000095555addffULL, 0x00000000, 0x02},  {11, 46, 27, 0x0000000556adbbffULL, 0x00000000, 0x00},
        {12, 42, 29, 0x000000001adb6f7fULL, 0x00000000, 0x01},  {13, 39, 32, 0x00000000036dddffULL, 0x00000000, 0x00},
        {14, 36, 34, 0x00000000003777ffULL, 0x00000000, 0x00},  {15, 34, 36, 0x000000000003df7fULL, 0x00000000, 0x01},
        {16, 32, 39, 0x000000000000fbffULL, 0x00000000, 0x00},  {17, 30, 41, 0x0000000000001fffULL, 0x00000000, 0x00},
        {18, 28, 43, 0x00000000000003ffULL, 0x00000000, 0x02},  {19, 26, 46, 0x000000000000007fULL, 0x00000000, 0x00},
        {20, 25, 48, 0x000000000000001fULL, 0x00000000, 0x10},  {21, 24, 50, 0x0000000000000007ULL, 0x00000000, 0x01},
        {22, 23, 53, 0x0000000000000001ULL, 0x00000000, 0x00},
    };
    if (mines <= 0 || width > 100) return false;
    if (height < 4 || height * width < 40) return true;
    if (height - 4 >= (int)std::size(rows)) return false;
    const Workspace::Row &row = rows[height - 4];
    if (width > row.last) return false;

    const int steps = width - row.first;
    const unsigned long long mask = steps < 64 ? (1ULL << steps) - 1 : ~0ULL;
    int limit = row.limit + CountBits()(row.low & mask) + CountBits()(row.extra & mask);
    if (steps > 64) limit += CountBits()(row.high & ((1U << (steps - 64)) - 1));
    return mines <= limit;
}

long double Scoring::ceff(const Board &board, long long scaled, long long clicks) const {
    static constexpr int beginner[] = {100, 105, 110, 115, 120, 125, 130, 135, 140, 145, 150, 155,
                                       160, 165, 170, 180, 190, 200, 210, 220, 230, 250, 270};
    static constexpr int intermediate[] = {100, 105, 110, 115, 120, 125, 130, 135, 140, 145, 150, 155, 160, 165, 170, 175, 180, 190};
    static constexpr int expert[] = {100, 105, 110, 115, 120, 125, 130, 135, 140, 145, 150};
    static constexpr long double points[] = {0.0015L, 0.002L, 0.003L, 0.005L, 0.007L, 0.01L, 0.015L, 0.02L,
                                             0.03L,   0.05L,  0.07L,  0.1L,   0.15L,  0.2L,  0.3L,   0.5L,
                                             0.7L,    1.0L,   2.0L,   5.0L,   15.0L,  60.0L, 300.0L, 1500.0L};

    if (scaled < 100 * clicks) return 0;
    const int height = std::min(board.rows, board.cols), width = std::max(board.rows, board.cols);
    span<const int> thresholds;
    int offset;
    if (height == 16 && width == 30 && board.mines == 99) {
        thresholds = {expert, std::size(expert)};
        offset = 12;
    } else if ((height == 9 && width == 9 && board.mines == 10) || belowEight(height, width, board.mines)) {
        thresholds = {beginner, std::size(beginner)};
        offset = 0;
    } else {
        thresholds = {intermediate, std::size(intermediate)};
        offset = 6;
    }

    // 档间按相邻分值的倍率插值，超过末档沿用最后一段的倍率。
    int upper = 1;
    while (upper + 1 < thresholds.size && scaled > thresholds[upper] * clicks)
        ++upper;
    const int lower = thresholds[upper - 1];
    const long double a = points[offset + upper - 1], b = points[offset + upper];
    if (scaled == thresholds[upper] * clicks) return b;
    if (scaled == lower * clicks) return a;
    const long double fraction = (long double)(scaled - lower * clicks) / ((thresholds[upper] - lower) * clicks);
    return a * std::pow(b / a, fraction);
}

int Scoring::budget(int threeBV, Ratio minThrP) const {
    assert_(threeBV >= 0 && minThrP.denominator > 0, "3BV 须非负，门槛须有限");
    if (minThrP.numerator == 0) return -1;
    const long long limit = 1LL * threeBV * minThrP.denominator / minThrP.numerator;
    return (int)std::min<long long>(limit, (std::numeric_limits<int>::max)());
}

long double Scoring::score(const Config &config, const Board &board, int clicks, Ratio minThrP) const {
    assert_(minThrP.denominator > 0, "门槛须有限");
    if (clicks == 0 || !minThrP.reached(board.threeBV, clicks)) return 0;
    if (config.mode == Config::Mode::ThrP) return 1;
    if (config.mode == Config::Mode::Eff) {
        const int delta = board.threeBV - clicks;
        const int divisor = std::gcd(delta, clicks);
        return std::exp2(20.0L * (delta / divisor) / (clicks / divisor));
    }
    return ceff(board, 100LL * board.threeBV, clicks);
}

} // 命名空间 mss::thrp
