#pragma once

#include "algo/thrp_engine/bruteforce/strategy.h"
#include "algo/thrp_engine/strategy/nn/network.h"
#include "core/datastructure/dynamic_bitset.h"
#include "game/position.h"

#include <functional>

namespace mss {

// 协调证优、雷图筛选和策略搜索，按配置给出首招与 ThrP 分布。
struct ThrP {
    struct Config {
        // 证明与残局搜索未给出首招时使用的中局策略。NN 只用于中级。
        enum class Fallback { None = 0, JavaSafeEff = 1, NN = 2 };

        struct Takeover {
            int minThrPPercent; // 0 表示保留全部合法摆法。
            int maxLayouts; // 进入暴力搜索的摆法数上限，含等号。
            int rootMemoryMiB;
            int domLimit; // 全部首招共享的首次余击查询上限。
        };
        Takeover beginner, cus;
        thrp::Scoring::Config::Mode scoring;
        bool moveOnlyIfProved; // 证优成功即只返回首招，跳过筛选和评分；证优未成功仍按配置搜索。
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
        // 枚举阶段以下四项为零，搜索阶段沿用筛选结束时的统计。
        unsigned long long rootAnalyzed; // 已筛过的合法摆法数。
        unsigned long long rootEligible; // 已筛过的摆法中能达到目标的数量。
        unsigned long long rootDomCalls; // 逐盘筛选进入精确余击求解的次数。
        unsigned long long rootNodes; // 联合筛选处理的中间状态数，回退到逐盘筛选时保留。
        unsigned long long searchQueries; // 搜索中累计的首次余击查询数，搜索前为零。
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
        enum class Engine { None = 0, MoveProof = 1, BruteForce = 2, JavaSafeEff = 3, NN = 4, WeightsUnavailable = 5 };

        Completion completion;
        Reason reason;
        Engine engine;
        long double legal; // 筛选前的合法摆法总数。
        thrp::Strategy::Result strategy; // 持有首招、评估结果和分布；只返回招法时仅填招法。

        vector<thrp::Network::Candidate> networkMoves; // 存活候选，按网络评分降序。唯一存活招免推理。

        // 返回当前结果的第一招；没有可用招法时返回空招。
        thrp::Move move() const { return networkMoves.size ? networkMoves[0].move : strategy.move(); }
    };

    bool isBeginner(int rows, int cols, int mines) const { return rows == 9 && cols == 9 && mines == 10; }

    // 是否能对给定格数执行证优和策略搜索。cells 为盘面格数。
    bool supportsSize(int cells);

    // state 须属于 positions 且有解。flags 是实旗，spent 是开局至今已付点击，含插拔旗。
    // requested 借用至返回，空时全盘选招，非空时只评估指定格号，跳过自动证优与 JavaSafeEff。
    // 超过 512 格时只计算合法摆法和配置允许的后备招。
    // 同一线程的筛选阶段回调不得开始任何位宽的筛选；搜索阶段回调不得进入同位宽的策略求解。
    Result analyze(Position::State &state, Position::Pool &positions, const DynamicBitset &flags, int spent,
                   const vector<int> &requested, const Config &config, const std::function<void(const Progress &)> &progress = {},
                   const std::function<const thrp::Network::Weights *()> &loadNetwork = {});

  private:
    void offerFallback(const thrp::Move &move, Result &result);
};

} // 命名空间 mss
