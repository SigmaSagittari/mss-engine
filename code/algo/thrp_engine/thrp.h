#pragma once

#include "algo/thrp_engine/bruteforce/strategy.h"
#include "core/datastructure/dynamic_bitset.h"
#include "game/position.h"

#include <functional>

namespace mss {

// 协调证优、雷图筛选和策略搜索，按配置给出首招与 ThrP 分布。
struct ThrP {
    struct Config {
        // 得不到 ThrP 首招时，是否允许从确定安全的招法中选择。
        enum class Fallback { None = 0, JavaSafeEff = 1 };

        unsigned long long maxLayouts; // 进入根筛选的合法摆法数上限，含等号。
        bool moveOnlyIfProved; // 证优成功即只返回首招，跳过筛选和评分；证优未成功仍按配置搜索。
        thrp::Strategy::Config strategy;
        Fallback fallback;
    };

    struct Progress {
        enum class Phase { // 网页按这些编号显示进度。
            Enumeration = 0, // 已求出合法摆法总数，即将筛选。
            Filtering = 1, // 筛选可达到目标的雷图。
            Search = 2 // 在通过筛选的雷图上评估策略。
        };
        Phase phase;
        long double legal; // 筛选前的合法摆法总数。
        thrp::LayoutStatistics filtered; // 策略搜索期间沿用根筛选结束时的统计。
        unsigned long long searchQueries; // 策略搜索已占用的首次查询次数，筛选阶段为 0。
    };

    struct Result {
        // 分析完成状态，编号用于网页响应。3 保留给旧版 InvalidBoard。无解盘面现在用 JSON errorCode 报告。
        enum class Completion {
            Exact = 0, // 分析完成，含没有可达标摆法的情况。
            TooManyLayouts = 1, // 合法摆法数超过筛选上限。
            QueryLimit = 2, // 搜索需要新查询时额度已用完，保留已完成的评估。
            ProofOnly = 4, // 按配置在证出最优首招后直接返回。
            UnsupportedBoard = 5 // 尺寸超过策略搜索上限。
        };
        // 首招的最优性依据，编号用于网页响应。后备招与未完成的普通搜索可返回招法而无最优性结论。
        enum class Reason {
            None = 0,
            Proved = 1, // 规则直接证优，或完整搜索达到了评分上界。
            Searched = 2 // 完整搜索判定最优。
        };
        // 返回的首招来自哪个模块，编号用于网页响应。
        enum class Engine { None = 0, MoveProof = 1, BruteForce = 2, JavaSafeEff = 3 };

        Completion completion;
        Reason reason;
        Engine engine;
        long double legal; // 筛选前的合法摆法总数。
        thrp::Strategy::Result strategy; // 持有首招、评估结果和分布；只返回招法时仅填招法。

        // 返回当前结果的第一招；没有可用招法时返回空招。
        thrp::Move move() const { return strategy.evaluations.size ? strategy.evaluations[0].move : thrp::Move{}; }
    };

    // state 须属于 positions 且有解。flags 是实旗，spent 是开局至今已付点击，含插拔旗。
    // requested 借用至返回，空时全盘选招，非空时只评估指定格号并跳过自动证优和回退。
    // 超过 512 格时只计算合法摆法和配置允许的后备招。回调不可重入同一掩码位宽的分析。
    Result analyze(Position::State &state, Position::Pool &positions, const DynamicBitset &flags, int spent,
                   const vector<int> &requested, const Config &config, const std::function<void(const Progress &)> &progress = {});

  private:
    template <int Words> Result analyzeSized(Position::State &state, Position::Pool &positions, const DynamicBitset &flags, int spent,
                                            const vector<int> &requested, const Config &config, const std::function<void(const Progress &)> &progress);
    void offerFallback(const thrp::Move &move, Result &result);
};

} // 命名空间 mss
