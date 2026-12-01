#pragma once

#include "algo/thrp_engine/bruteforce/scoring.h"
#include "core/datastructure/vector.h"
#include "core/datastructure/vector_pool.h"

namespace mss {

// 在已通过 ThrP 筛选的雷图上求解共享策略并评估首招。
struct ThrPStrategy {
    struct Config {
        ThrPScoring::Config scoring;
        std::size_t queryLimit;
    };

    struct Result {
        struct Ratio {
            int numerator;
            int denominator;
            vectorPool<int>::vector won; // 来自所属 Result 的 winsByExtraClicks，从 0 次额外点击起计数。
            int discarded;
            int unsearched;
        };

        struct Evaluation {
            ThrPMove move;
            long double scoreSum; // 累计加权分。
            std::size_t completed;
            std::size_t won;
            bool reachedUpperBound;
            vectorPool<Ratio>::vector distribution; // 来自所属 Result 的 distributions，重新求解或销毁后失效。

            Evaluation(const ThrPMove &move)
                : move(move), scoreSum(0), completed(0), won(0), reachedUpperBound(false), distribution{} {}
        };

        // 普通搜索无招法时仍可返回一条空动作记录，用来呈现已经完成的盘面或部分搜索结果。
        vector<Evaluation> evaluations;
        vectorPool<Ratio> distributions;
        vectorPool<int> winsByExtraClicks;
        std::size_t queries;
        bool exhausted;

        Result() : queries(0), exhausted(false) {}
    };

    // layouts 与 geometry、root 属于同一盘面，余击从 root 起计。spent 是已付点击数，目标百分数须为正。
    // requested 使用该盘面格号，非空时评估指定格的首招。空时搜索最优首招，fixed 非空时只评估这条已证首招。
    // 输入和回调借用至返回；覆写 result，分布切片由 result 持有。预算耗尽时保留已完成结果并置 exhausted。
    template <int Words> void solve(const ThrPGeometry<Words> &geometry, const vector<ThrPLayout<Words>> &layouts,
                                    const ThrPView<Words> &root, int spent, const ThrPMove &fixed, const Config &config,
                                    Result &result, ThrPObserver<std::size_t> progress = {}, span<const int> requested = {});

  private:
    template <int Words, typename Score> struct Solver;
};

} // 命名空间 mss
