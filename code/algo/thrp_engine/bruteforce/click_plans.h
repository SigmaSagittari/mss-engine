#pragma once

#include <limits>

#include "algo/thrp_engine/bruteforce/strategy_type.h"
#include "core/datastructure/span.h"
#include "core/datastructure/vector_pool.h"

namespace mss {

// 为单张雷图构造可复用的点击方案，并用它们查询余击和可行首招。
struct ThrPClickPlans {
    static constexpr int overBudget = -1;
    enum class Coverage { Untried, Unavailable, RootOptimum, Complete };

    template <int Words> struct Pool {
        // 清空方案，保留容量。此池的 Result 切片全部失效。
        void clear();

      private:
        friend struct ThrPClickPlans;
        struct Plan;
        using Plans = typename vectorPool<Plan>::vector;

        vectorPool<Plan> plans;
        vectorPool<ThrPCells<Words>> components;
        vectorPool<Plans> regions;
    };

    template <int Words> struct Result {
        Coverage coverage;
        // 切片来自配套的 Pool。完整方案只有一段，根最优方案按独立区域分段。
        typename vectorPool<typename Pool<Words>::Plans>::vector regions;
    };

    template <int Words> struct Estimate {
        static constexpr int maxCenters = 64;
        static constexpr std::uint16_t noChord = std::numeric_limits<std::uint16_t>::max();

        ThrPCells<Words> opens;
        ThrPCells<Words> bestChords;
        ThrPCells<Words> chordMask;
        // 危险：estimate 只写 chordMask 置位数个代价，省去初始化尾部；按格号升序读取有效前缀。
        std::uint16_t chordCosts[maxCenters];

        // cell 使用盘面格号，方案未包含该双击时返回 noChord。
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

    // geometry、layout 和 root 描述同一张雷图，optimum 是 root 的最少余击，budget 为根部点击预算。
    // 将方案追加到 pool。返回覆盖范围和切片，清池或销毁后失效；不能构造时返回 Unavailable。
    template <int Words> Result<Words> build(const ThrPGeometry<Words> &geometry, const ThrPStrategyBoard<Words> &layout,
                                             const ThrPView<Words> &root, int optimum, int budget, Pool<Words> &pool);
    // plans 是同一雷图的完整方案，仍属于原 pool。返回 view 的最少余击，超过预算时返回 overBudget。
    template <int Words> int minimum(const ThrPGeometry<Words> &geometry, const ThrPStrategyBoard<Words> &layout,
                                     const ThrPView<Words> &view, const Result<Words> &plans, const Pool<Words> &pool, int budget);
    // plans 必须可用并属于原 pool，optimum 为 view 的余击下界。
    // 覆写在下界内可用的单开、双击及双击代价；reuseChordCosts 为真时借用 result 中同一局面已有的双击代价。
    template <int Words> void estimate(const ThrPGeometry<Words> &geometry, const ThrPStrategyBoard<Words> &layout,
                                      const ThrPView<Words> &view, const Result<Words> &plans, const Pool<Words> &pool,
                                      int optimum, Estimate<Words> &result, bool reuseChordCosts = false);

  private:
    template <int Words> struct Cost;
    template <int Words> struct Workspace;
    template <int Words> Workspace<Words> &getWorkspace();
    template <int Words> Cost<Words> measure(const typename Pool<Words>::Plan &plan, span<const ThrPCells<Words>> components,
                                            const ThrPCells<Words> &hidden, const ThrPCells<Words> &active, const ThrPCells<Words> &revealed,
                                            const ThrPCells<Words> &missing, const ThrPCells<Words> *adjacent);
    template <int Words> ThrPCells<Words> activeChords(const ThrPCells<Words> &hidden, const ThrPCells<Words> *adjacent);
};

} // 命名空间 mss
