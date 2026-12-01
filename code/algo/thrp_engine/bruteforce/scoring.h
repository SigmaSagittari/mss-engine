#pragma once

#include <compare>

#include "algo/thrp_engine/thrp_type.h"

namespace mss {

// 按给定目标和评分模式计算单张雷图的结算分。
struct ThrPScoring {
    struct Zne {
        int threeBV;
        int clicks;
    };

    struct Config {
        enum class Mode { Exponential, Ceff, GoalEff };
        Mode mode;
        int minThrPPercent;
    };

    struct Score {
        int goals;
        long double points;

        Score operator+(const Score &rhs) const { return {goals + rhs.goals, points + rhs.points}; }
        Score operator-(const Score &rhs) const { return {goals - rhs.goals, points - rhs.points}; }
        Score &operator+=(const Score &rhs) { return *this = *this + rhs; }
        Score &operator-=(const Score &rhs) { return *this = *this - rhs; }
        std::partial_ordering operator<=>(const Score &) const = default;
    };

    // board 提供难度，zne 给出同一雷图的 3BV 和累计点击数。
    // 0 次点击或未达配置的 ThrP 门槛时返回零分；GoalEff 达标时另计一个目标。
    Score score(Zne zne, const ThrPBoard &board, const Config &config);
};

} // 命名空间 mss
