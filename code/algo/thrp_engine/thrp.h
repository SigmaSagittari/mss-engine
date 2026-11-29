#pragma once

#include "algo/thrp_engine/bruteforce/layout_filter/layout_filter.h"
#include "algo/thrp_engine/bruteforce/strategy.h"
#include "core/datastructure/dynamic_bitset.h"
#include "game/position.h"

namespace mss {

struct ThrP {
    static constexpr int defaultMinThrPPercent = 200;
    static constexpr std::uint64_t defaultJointMemory = 2560ULL * 1024 * 1024;

    enum class Fallback { None = 0, JavaSafeEff = 1 };

    struct FilterConfig {
        std::size_t maxLayouts;
        std::uint64_t jointMemory;
        int minThrPPercent;
    };

    struct Config {
        FilterConfig filter;
        std::size_t maxQueries;
        bool moveOnlyIfProved;
        bool useCeff;
        Fallback fallback;
    };

    enum class Status { Exact, TooManyLayouts, QueryLimit, ProofOnly = 4, UnsupportedBoard = 5 }; // 网页响应使用这些编号。
    enum class Reason { None, Proved, Searched };
    enum class Engine { None = 0, MoveProof = 1, BruteForce = 2, JavaSafeEff = 3 };

    struct Progress {
        enum class Phase { Enumeration, Filtering, Search };
        Phase phase;
        long double legal;
        ThrPFilterProgress filtered;
        std::size_t searchQueries;
    };

    struct Result {
        Status status;
        Reason reason;
        Engine engine;
        ThrPMove move;
        long double legal;
        std::size_t eligible;
        std::size_t rootDomCalls;
        std::uint64_t rootNodes;
        ThrPStrategyResult strategy;

        long double expectedScore() const { return strategy.scoreSum / legal; }
    };

    // state 须有解并借用 positions，最多 512 格。flags 和盘面使用相同格号，点击数包含插旗和拔旗。
    Result analyze(Position::State &state, Position::Pool &positions, const DynamicBitset &flags, int spent,
                   const Config &config, ThrPObserver<Progress> progress = {});

    // 超过 512 格的局面可直接尝试 SafeEFF，无需提供累计点击数。
    Result analyzeUnsupported(Position::State &state, Position::Pool &positions, const DynamicBitset &flags, Fallback fallback);

  private:
    template <int Words> struct Workspace;
    template <int Words> Workspace<Words> &getWorkspace();
    template <int Words> Result analyzeSized(Position::State &state, Position::Pool &positions, const DynamicBitset &flags, int spent,
                                             const Config &config, ThrPObserver<Progress> progress);
    ThrPMove safeEff(const Position::State &state, const Position::Pool &positions, const Position::ProbabilityResult &probability,
                     const DynamicBitset &flags);
};

} // 命名空间 mss
