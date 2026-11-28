#pragma once

#include "algo/thrp_engine/bruteforce/layout_filter/layout_filter.h"
#include "algo/thrp_engine/bruteforce/strategy.h"
#include "game/position.h"

namespace mss {

struct ThrP {
    static constexpr int defaultMinThrPPercent = 200;
    static constexpr std::uint64_t defaultJointMemory = 2560ULL * 1024 * 1024;
    static constexpr Position::Config defaultPositionConfig{{18, ShapeSolverConfig::Order::Auto, 10, nullptr}};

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

    enum class Status { Exact, TooManyLayouts, QueryLimit, InvalidBoard, ProofOnly };
    enum class Reason { None, Proved, Searched };
    enum class Engine { None = 0, MoveProof = 1, BruteForce = 2, JavaSafeEff = 3 };

    struct Progress {
        enum class Phase { Enumeration, Filtering, Search };
        Phase phase;
        long double legal;
        ThrPLayoutFilter::Progress filtered;
        std::size_t searchQueries;
    };

    struct FilterResult {
        Status status;
        long double legal;
        ThrPLayoutFilter::Result filtered;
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
        ThrPStrategy::Result strategy;

        long double expectedScore() const { return strategy.scoreSum / legal; }
    };

    // checked 与 positions 来自同一盘面，尺寸由 ThrPBoard 指定。点击数包含插旗和拔旗。
    Result analyze(Position::CheckedResult &checked, Position::Pool &positions, const ThrPCells &flags, int spent,
                   const Config &config, ThrPObserver<Progress> progress = {});
    FilterResult filterLayouts(const ObservedBoard::Result &board, const ThrPCells &flags, int spent, const FilterConfig &config);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    Position::CheckedResult count(const ObservedBoard::Result &board);
};

} // 命名空间 mss
