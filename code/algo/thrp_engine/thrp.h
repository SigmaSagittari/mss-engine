#pragma once

#include "algo/thrp_engine/bruteforce/layout_filter/layout_filter.h"
#include "algo/thrp_engine/bruteforce/strategy.h"
#include "core/datastructure/dynamic_bitset.h"
#include "game/position.h"

namespace mss {

// 协调证优、雷图筛选和策略搜索，按配置给出首招与 ThrP 分布。
struct ThrP {
    static constexpr int defaultMinThrPPercent = 200;
    static constexpr std::uint64_t defaultJointMemory = 2560ULL * 1024 * 1024;

    enum class Fallback { None = 0, JavaSafeEff = 1 };

    struct FilterConfig {
        std::size_t maxLayouts;
        std::uint64_t jointMemory;
    };

    struct Config {
        FilterConfig filter;
        bool moveOnlyIfProved;
        ThrPStrategy::Config strategy;
        Fallback fallback;
    };

    enum class Status { Exact, TooManyLayouts, QueryLimit, ProofOnly = 4, UnsupportedBoard = 5 }; // 网页响应使用这些编号。
    enum class Reason { None, Proved, Searched };
    enum class Engine { None = 0, MoveProof = 1, BruteForce = 2, JavaSafeEff = 3 };

    struct Progress {
        enum class Phase { Enumeration, Filtering, Search };
        Phase phase;
        long double legal;
        ThrPLayoutFilter::Progress filtered;
        std::size_t searchQueries;
    };

    struct Result {
        Status status;
        Reason reason;
        Engine engine;
        long double legal;
        std::size_t eligible;
        std::size_t rootDomCalls;
        std::uint64_t rootNodes;
        ThrPStrategy::Result strategy;

        // 返回当前结果的第一招；没有可用招法时返回空招。
        ThrPMove move() const { return strategy.evaluations.size ? strategy.evaluations[0].move : ThrPMove{}; }
    };

    // state 须有解并属于 positions，最多 512 格。flags 和 requested 使用盘面格号，spent 包括插旗和拔旗。
    // requested 为空时搜索全盘。回调仅在调用期间使用，返回结果持有评估与分布；状态标明是否完成搜索。
    Result analyze(Position::State &state, Position::Pool &positions, const DynamicBitset &flags, int spent,
                   const Config &config, ThrPObserver<Progress> progress = {}, span<const int> requested = {});

    // 用于超出搜索尺寸的有解盘面，state、positions 与 flags 须对应同一局面。
    // 返回合法摆法数及 UnsupportedBoard 状态，配置允许且可用时附带一条 SafeEFF 招法。
    Result analyzeUnsupported(Position::State &state, Position::Pool &positions, const DynamicBitset &flags, Fallback fallback);

  private:
    template <int Words> struct Workspace;
    template <int Words> Workspace<Words> &getWorkspace();
    template <int Words> Result analyzeSized(Position::State &state, Position::Pool &positions, const DynamicBitset &flags, int spent,
                                             const Config &config, ThrPObserver<Progress> progress, span<const int> requested);
    ThrPMove safeEff(const Position::State &state, const Position::Pool &positions, const Position::ProbabilityResult &probability,
                     const DynamicBitset &flags);
};

} // 命名空间 mss
