#include "algo/thrp_engine/bruteforce/scoring.h"

#include <cmath>

#include "algo/thrp_engine/bruteforce/ceff.h"

namespace mss {

ThrPScoring::Score ThrPScoring::score(Zne zne, const ThrPBoard &board, const Config &config) {
    const int total = zne.clicks, scaled = 100 * zne.threeBV;
    if (total == 0 || scaled < (long long)config.minThrPPercent * total) return {};
    if (config.mode != Config::Mode::Ceff)
        return {config.mode == Config::Mode::GoalEff, std::exp2(20.0L * (zne.threeBV - total) / total)};

    const span<const Ceff::Point> table = Ceff().table(board.rows, board.cols, board.mines);
    if (scaled < table[0].percent * total) return {};
    // 超过最高档时继续使用最后一段的增长倍率。
    const int last = table.size - 1;
    int upper = 1;
    while (upper < last && scaled > table[upper].percent * total) ++upper;
    const Ceff::Point &a = table[upper - 1], &b = table[upper];
    if (scaled == b.percent * total) return {0, b.score};
    const long double fraction = (long double)(scaled - a.percent * total) / ((b.percent - a.percent) * total);
    return {0, a.score * std::pow(b.score / a.score, fraction)};
}

} // 命名空间 mss
