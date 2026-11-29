#pragma once

#include <limits>

#include "algo/thrp_engine/bruteforce/strategy_type.h"
#include "core/datastructure/span.h"
#include "core/datastructure/vector_pool.h"

namespace mss {

template <int Words> struct ThrPClickPlans {
    static constexpr int overBudget = -1;
    enum class Coverage { Untried, Unavailable, RootOptimum, Complete };

  private:
    static constexpr int maxCenters = 64;

    struct Plan {
        ThrPCells<Words> chords;
        ThrPCells<Words> flags;
        ThrPCells<Words> independent;
        vectorPool<ThrPCells<Words>>::vector components;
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
        vectorPool<ThrPCells<Words>> components;
        vectorPool<Plans> regions;

        void clear();
    };

    struct Estimate {
        static constexpr std::uint16_t noChord = std::numeric_limits<std::uint16_t>::max();

        ThrPCells<Words> opens;
        ThrPCells<Words> bestChords;
        ThrPCells<Words> chordMask;
        // 危险：estimate 只写 chordMask 置位数个代价，省去初始化尾部；按格号升序读取有效前缀。
        std::uint16_t chordCosts[maxCenters];

        std::uint16_t chordCost(int cell) const {
            if (!chordMask.test(cell)) return noChord;
            const int word = cell / 64;
            const std::uint64_t lower = (std::uint64_t{1} << (cell % 64)) - 1;
            int rank = CountBits()(chordMask.word(word) & lower);
            if (word > 0) rank += CountBits()(chordMask.word(0));
            if constexpr (Words >= 4) {
                if (word > 1) rank += CountBits()(chordMask.word(1));
                if (word > 2) rank += CountBits()(chordMask.word(2));
            }
            if constexpr (Words >= 8) {
                if (word > 3) rank += CountBits()(chordMask.word(3));
                if (word > 4) rank += CountBits()(chordMask.word(4));
                if (word > 5) rank += CountBits()(chordMask.word(5));
                if (word > 6) rank += CountBits()(chordMask.word(6));
            }
            return chordCosts[rank];
        }
    };

    Result build(const ThrPGeometry<Words> &geometry, const ThrPStrategyBoard<Words> &layout, const ThrPView<Words> &root, int optimum, int budget, Pool &pool);
    // 仅查询完整方案，返回最少剩余点击；超过预算时返回 overBudget。
    int minimum(const ThrPGeometry<Words> &geometry, const ThrPStrategyBoard<Words> &layout, const ThrPView<Words> &view, const Result &plans, const Pool &pool, int budget);
    // optimum 是当前余击下界，到达下界时收集可用动作。
    // reuseChordCosts 为 true 时保留 result 中同一局面已算的双击余击。
    void estimate(const ThrPGeometry<Words> &geometry, const ThrPStrategyBoard<Words> &layout, const ThrPView<Words> &view, const Result &plans, const Pool &pool,
                  int optimum, Estimate &result, bool reuseChordCosts = false);

  private:
    struct Cost {
        int clicks;
        ThrPCells<Words> opens, chords;
    };
    struct Workspace;
    Workspace &getWorkspace();
    Cost measure(const Plan &plan, span<const ThrPCells<Words>> components, const ThrPCells<Words> &hidden, const ThrPCells<Words> &active,
                 const ThrPCells<Words> &revealed, const ThrPCells<Words> &missing, const ThrPCells<Words> *adjacent);
    ThrPCells<Words> activeChords(const ThrPCells<Words> &hidden, const ThrPCells<Words> *adjacent);
};

} // 命名空间 mss
