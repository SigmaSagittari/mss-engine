#include "algo/thrp_engine/bruteforce/scoring.h"
#include "core/datastructure/span.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace mss::thrp {

bool Scoring::belowEight(int height, int width, int mines) {
    // alldiffs.txt 的 < 8 雷数上限。短边 4 到 22，每个短边存起始上限及长边逐格增加时的增量。
    static constexpr unsigned char firstLimits[] = {14, 14, 14, 16, 18, 21, 24, 27, 29, 32, 34, 36, 39, 41, 43, 46, 48, 50, 53};
    static constexpr int deltaOffsets[] = {0, 90, 182, 260, 326, 382, 429, 470, 505, 535, 561, 583, 602, 618, 631, 641, 648, 653, 656, 657};
    // 每位表示上限是否增加一雷，增加两雷的位置再由 doubleIncrements 补一雷。
    static constexpr unsigned char incrementBits[] = {
        0xdb, 0xad, 0xaa, 0x24, 0x22, 0x84, 0x10, 0x04, 0x01, 0x81, 0x80, 0x7c, 0xef, 0x9a, 0x92, 0x44,
        0x44, 0x88, 0x10, 0x41, 0x08, 0x42, 0xd0, 0x7f, 0xb7, 0xaa, 0xa4, 0x88, 0x88, 0x84, 0x48, 0x88,
        0xf0, 0xbf, 0x5b, 0x95, 0x92, 0x24, 0x89, 0x44, 0xc4, 0xbf, 0xb7, 0xaa, 0x52, 0x4a, 0x92, 0xe4,
        0xff, 0x6d, 0xd5, 0x54, 0x2a, 0xe5, 0xbf, 0x5b, 0xab, 0xaa, 0xd2, 0xff, 0x6e, 0xab, 0x55, 0xff,
        0xde, 0xb6, 0xb5, 0xff, 0xee, 0xb6, 0xff, 0xef, 0xee, 0xbf, 0xef, 0xfd, 0xef, 0xff, 0xff, 0xff,
        0xff, 0xff, 0x01,
    };
    static constexpr int doubleIncrements[] = {184, 263, 326, 330, 382, 430, 505, 583, 632, 652, 653};

    if (mines <= 0 || width > 100) return false;
    if (height < 4 || height * width < 40) return true;
    const int row = height - 4;
    if (row + 1 >= (int)std::size(deltaOffsets)) return false;
    const int firstWidth = std::max(height, (40 + height - 1) / height);
    const int begin = deltaOffsets[row], end = begin + width - firstWidth;
    if (end > deltaOffsets[row + 1]) return false;

    int limit = firstLimits[row];
    for (int i = begin; i < end; ++i)
        limit += (incrementBits[i / 8] >> (i % 8)) & 1;
    for (int i : doubleIncrements)
        if (begin <= i && i < end) ++limit;
    return mines <= limit;
}

long double Scoring::ceff(int scaled, int total, const Board &board) {
    // 不同难度共用分值阶梯，各自从阶梯的不同位置开始，并使用各自的百分数档位。
    static constexpr int beginner[] = {100, 105, 110, 115, 120, 125, 130, 135, 140, 145, 150, 155,
                                       160, 165, 170, 180, 190, 200, 210, 220, 230, 250, 270};
    static constexpr int intermediate[] = {100, 105, 110, 115, 120, 125, 130, 135, 140, 145, 150, 155,
                                           160, 165, 170, 175, 180, 190};
    static constexpr int expert[] = {100, 105, 110, 115, 120, 125, 130, 135, 140, 145, 150};
    const int height = std::min(board.rows, board.cols), longSide = std::max(board.rows, board.cols);
    const bool isExpert = height == 16 && longSide == 30 && board.mines == 99;
    const bool isBeginner = !isExpert && ((height == 9 && longSide == 9 && board.mines == 10) || belowEight(height, longSide, board.mines));
    const span<const int> thresholds = isExpert ? span<const int>{expert, std::size(expert)} :
        isBeginner ? span<const int>{beginner, std::size(beginner)} : span<const int>{intermediate, std::size(intermediate)};
    static constexpr long double scores[] = {
        0.0015L, 0.002L, 0.003L, 0.005L, 0.007L, 0.01L, 0.015L, 0.02L,
        0.03L, 0.05L, 0.07L, 0.1L, 0.15L, 0.2L, 0.3L, 0.5L,
        0.7L, 1.0L, 2.0L, 5.0L, 15.0L, 60.0L, 300.0L, 1500.0L
    };
    if (scaled < thresholds[0] * total) return 0;
    // 超过最高档时继续使用最后一段的增长倍率。
    int upper = 1;
    while (upper + 1 < thresholds.size && scaled > thresholds[upper] * total) ++upper;
    const span<const long double> points{scores + (isExpert ? 12 : isBeginner ? 0 : 6), thresholds.size};
    if (scaled == thresholds[upper] * total) return points[upper];
    const int lower = thresholds[upper - 1], width = thresholds[upper] - lower;
    const long double fraction = (long double)(scaled - lower * total) / (width * total);
    return points[upper - 1] * std::pow(points[upper] / points[upper - 1], fraction);
}

Scoring::Score Scoring::score(int threeBV, int clicks, const Board &board, const Config &config) {
    const int scaled = 100 * threeBV;
    if (!clicks || scaled < (long long)config.minThrPPercent * clicks) return {};
    if (config.mode == Config::Mode::Ceff) return {0, ceff(scaled, clicks, board)};
    return {config.mode == Config::Mode::GoalEff, std::exp2(20.0L * (threeBV - clicks) / clicks)};
}

} // 命名空间 mss::thrp
