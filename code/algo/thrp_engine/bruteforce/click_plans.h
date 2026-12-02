#pragma once

#include <algorithm>

#include "algo/thrp_engine/thrp_type.h"
#include "core/datastructure/vector_pool.h"

namespace mss::thrp {

// 给定雷图上的点击方案。方案以需双击的中心为骨架，补齐单开及插拔旗的代价。
struct ClickPlans {
    static constexpr int maxCenters = 64; // 方案树用一个机器字编码候选双击中心。

    template <int Words> struct Pool {
        // 重置本轮方案，各 Result 的区域切片随之失效；保留已分配容量。
        void clear();

      private:
        friend struct ClickPlans;
        struct Plan;
        using Region = typename vectorPool<Plan>::vector;
        vectorPool<Plan> plans;
        vectorPool<Cells<Words>> components;
        vectorPool<Region> regions;
    };

    template <int Words> struct Result {
        enum class Coverage {
            Untried,      // 还未为这张雷图构建根局面方案。
            Unavailable,  // 特征或搜索规模超出建表能力，交给 DOM。
            Complete,     // 枚举了根部预算内的所有方案，可求后续局面的精确余击。
            RootOptimum   // 只覆盖根部逐盘最优方案，可用于判断招法能否保持根最优。
        };

        Coverage coverage;

        Result() : coverage(Coverage::Untried), regions{} {}
        bool hasPlans() const { return coverage == Coverage::Complete || coverage == Coverage::RootOptimum; }

      private:
        friend struct ClickPlans;
        vectorPool<typename Pool<Words>::Region>::vector regions;
    };

    template <int Words> struct Estimate {
        struct Bound {
            int clicks; // 采用该招所需总余击的下界，含该招。
            bool exact; // 下界可以达到。
        };

        Cells<Words> opens, bestChords; // 能以单开或双击对应格起步并达到本次余击下界。
        Cells<Words> chordMask; // 有双击代价的中心，包括无法达到本次下界的中心。
        typename Result<Words>::Coverage coverage; // 无方案时只写 Unavailable，其余字段无效。
        // 危险：为省去尾部初始化，estimate 首次按格号升序写入 chordMask 置位数个代价，只读有效前缀。
        unsigned short chordCosts[maxCenters];

        // remaining 是生成估计时的余击下界，rootMinimum 是根最少余击减去此后已付点击。
        Bound bound(const Move &move, int remaining, int rootMinimum) const;

      private:
        Bound chordBound(const Move &move, int remaining, int rootMinimum) const;
    };

    // optimum 是根局面的精确余击，budget 是从根起可付的余击。结果追加到 pool。
    template <int Words>
    Result<Words> build(const Board::Geometry<Words> &geometry, const KnownLayout<Words> &layout, const BoardState<Words> &root,
                        int optimum, int budget, Pool<Words> &pool);
    // plans 须为同一雷图的完整方案并仍属于原 pool。仅预算内有解时写 clicks。
    template <int Words>
    bool minimum(const Board::Geometry<Words> &geometry, const KnownLayout<Words> &layout, const BoardState<Words> &boardState,
                 const Result<Words> &plans, const Pool<Words> &pool, int budget, int &clicks);
    // plans 须可用且仍属于原 pool。已有同一观测的双击代价时，可保留代价，只更新能达到下界的首招。
    template <int Words>
    void estimate(const Board::Geometry<Words> &geometry, const KnownLayout<Words> &layout, const BoardState<Words> &boardState,
                  const Result<Words> &plans, const Pool<Words> &pool, int remaining,
                  Estimate<Words> &result, bool retainChordCosts);

  private:
    template <int Words> struct Workspace;
    template <int Words> Workspace<Words> &getWorkspace();
    template <int Words> struct Residual;
    template <int Words> struct Sweep;
};

template <int Words>
inline typename ClickPlans::Estimate<Words>::Bound ClickPlans::Estimate<Words>::bound(const Move &move, int remaining, int rootMinimum) const {
    using Kind = Move::Kind;
    using Coverage = typename Result<Words>::Coverage;
    if (coverage == Coverage::Unavailable) return {remaining, false};
    if (move.kind == Kind::Open) {
        const bool optimal = opens.test(move.cell);
        const int clicks = remaining + !optimal;
        if (coverage == Coverage::Complete) return {clicks, true};
        return {std::min(clicks, rootMinimum + 1), optimal};
    }
    if (move.kind == Kind::Chord || move.kind == Kind::OpenAndChord) return chordBound(move, remaining, rootMinimum);
    return {remaining, false};
}

} // 命名空间 mss::thrp
