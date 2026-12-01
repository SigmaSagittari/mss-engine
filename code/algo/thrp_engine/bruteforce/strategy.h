#pragma once

#include <compare>

#include "algo/thrp_engine/thrp_type.h"
#include "core/datastructure/vector.h"
#include "core/datastructure/vector_pool.h"

namespace mss {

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

    Score score(Zne zne, const ThrPBoard &board, const Config &config);
};

struct ThrPStrategyResult {
    struct Ratio {
        int numerator;
        int denominator;
        vectorPool<int>::vector won; // 在 winsByExtraClicks 中从 0 次额外点击起计数。
        int discarded;
        int unsearched;
    };

    struct Evaluation {
        ThrPMove move;
        long double scoreSum; // 累计加权分。
        std::size_t completed;
        std::size_t won;
        bool reachedUpperBound;
        vectorPool<Ratio>::vector distribution; // 在所属 Result 的 distributions 中读取。

        Evaluation(const ThrPMove &move)
            : move(move), scoreSum(0), completed(0), won(0), reachedUpperBound(false), distribution{} {}
    };

    // 普通搜索无招法时仍可返回一条空动作记录，用来呈现已经完成的盘面或部分搜索结果。
    vector<Evaluation> evaluations;
    vectorPool<Ratio> distributions;
    vectorPool<int> winsByExtraClicks;
    std::size_t queries;
    bool exhausted;

    ThrPStrategyResult() : queries(0), exhausted(false) {}
};

template <int Words> struct ThrPStrategy {
    using Result = ThrPStrategyResult;

    void solve(const ThrPGeometry<Words> &geometry, const vector<ThrPLayout<Words>> &layouts,
               const ThrPView<Words> &root, int spent, const ThrPMove &fixed, const ThrPScoring::Config &scoring,
               std::size_t queryLimit, Result &result, ThrPObserver<std::size_t> progress = {}, span<const int> requested = {});

  private:
    template <typename Score> struct Solver;
};

} // 命名空间 mss
