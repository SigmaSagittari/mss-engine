#pragma once

#include "algo/thrp_engine/bruteforce/strategy_type.h"
#include "core/datastructure/span.h"
#include "core/datastructure/vector_pool.h"

namespace mss {

struct ThrPClickPlans {
    static constexpr int overBudget = -1;
    enum class Coverage { Untried, Unavailable, RootOptimum, Complete };

  private:
    struct Plan {
        ThrPCells chords;
        ThrPCells flags;
        ThrPCells independent;
        vectorPool<ThrPCells>::vector components;
    };
    using Plans = vectorPool<Plan>::vector;

  public:
    struct Result {
        Coverage coverage;
        // 切片来自 Pool::regions，清空后失效。完整方案只有一段，根最优方案按独立区域存放。
        vectorPool<Plans>::vector regions;
    };

    struct Pool {
        vectorPool<Plan> plans;
        vectorPool<ThrPCells> components;
        vectorPool<Plans> regions;

        void clear();
    };

    struct Estimate {
        ThrPCells opens;
        ThrPCells bestChords;
        std::uint8_t chords[ThrPBoard::cells]; // 255 表示所存方案均未使用此双击。
    };

    Result build(const ThrPStrategyBoard &layout, const ThrPView &root, int optimum, int budget, Pool &pool);
    // 仅查询完整方案，返回最少剩余点击；超过预算时返回 overBudget。
    int minimum(const ThrPStrategyBoard &layout, const ThrPView &view, const Result &plans, const Pool &pool, int budget);
    // optimum 是当前局面的余击下界。到达下界时收集可用动作，同时计算每个双击的最少余击。
    void estimate(const ThrPStrategyBoard &layout, const ThrPView &view, const Result &plans, const Pool &pool,
                  int optimum, Estimate &result);

  private:
    struct Cost {
        int clicks;
        ThrPCells opens, chords;
    };
    struct Workspace;
    Workspace &getWorkspace();
    Cost measure(const Plan &plan, span<const ThrPCells> components, const ThrPCells &hidden, const ThrPCells &active,
                 const ThrPCells &revealed, const ThrPCells &missing, const ThrPCells *adjacent);
    ThrPCells activeChords(const ThrPCells &hidden, const ThrPCells *adjacent);
};

} // 命名空间 mss
