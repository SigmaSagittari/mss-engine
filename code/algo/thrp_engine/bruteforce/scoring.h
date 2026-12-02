#pragma once

#include <compare>

#include "algo/thrp_engine/thrp_type.h"

namespace mss::thrp {

// 按给定目标和评分模式计算单张雷图的结算分。
struct Scoring {
    struct Config {
        enum class Mode {
            Exponential, // 按 3BV 与总击的比值给指数分。
            Ceff, // 按盘面难度对应的效率表计分。
            GoalEff // 优先比较达标数，达标数相同再比较指数分。
        };

        Mode mode;
        int minThrPPercent; // 达标下限，单位为百分数。单盘 score 中 0 表示不设此门槛，策略搜索要求正数。
    };

    struct Score {
        int goals; // GoalEff 下计入的达标局数，其他模式为 0。
        long double points; // 所选模式的分数，可在多张雷图间累加。

        Score operator+(const Score &rhs) const { return {goals + rhs.goals, points + rhs.points}; }
        Score operator-(const Score &rhs) const { return {goals - rhs.goals, points - rhs.points}; }
        Score &operator+=(const Score &rhs) { return *this = *this + rhs; }
        Score &operator-=(const Score &rhs) { return *this = *this - rhs; }
        // 先比较 goals，只有 goals 相同时才比较 points。
        std::partial_ordering operator<=>(const Score &) const = default;
    };

    // 3BV 与总击（含插拔旗）对应同一雷图；0 击或低于门槛返回零分。
    Score score(int threeBV, int clicks, const Board &board, const Config &config);

  private:
    // 判断某个图的难度（WOM 难度） 是否低于 8。
    bool belowEight(int height, int width, int mines);
    long double ceff(int scaled, int total, const Board &board);
};

} // 命名空间 mss::thrp
