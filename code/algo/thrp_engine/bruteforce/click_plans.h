#pragma once

#include <algorithm>

#include "algo/thrp_engine/board.h"
#include "algo/thrp_engine/bruteforce/search_moves.h"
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
        Cells<Words> mines;
        vectorPool<typename Pool<Words>::Region>::vector regions;
    };

    struct Minimum {
        bool found; // 是否在给定预算内求得最少余击。
        int clicks; // found 为真时有效。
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
        Bound bound(const SearchMoves::Step &move, int remaining, int rootMinimum) const;

      private:
        Bound chordBound(const SearchMoves::Step &move, int remaining, int rootMinimum) const;
    };

    // optimum 是这张雷图在根局面的精确余击，budget 是从根起可付的余击。
    // 保存 mines，并向 pool 追加方案；pool.clear() 后方案失效。
    template <int Words>
    Result<Words> build(const Board::Geometry<Words> &geometry, const Cells<Words> &mines,
                        const BoardState<Words> &root, int optimum, int budget, Pool<Words> &pool);
    // plans 须为完整方案并仍属于原 pool。预算含在当前局面纠正错旗所需的点击。
    template <int Words>
    Minimum minimum(const Board::Geometry<Words> &geometry, const BoardState<Words> &boardState,
                 const Result<Words> &plans, const Pool<Words> &pool, int budget);
    // plans 须可用且仍属于原 pool。按当前揭格与实旗计算双击代价和能达到 remaining 的首招。
    template <int Words>
    void estimate(const Board::Geometry<Words> &geometry, const BoardState<Words> &boardState,
                  const Result<Words> &plans, const Pool<Words> &pool, int remaining,
                  Estimate<Words> &result);

    // 观测不变、下界改变时，只覆写 opens 与 bestChords。双击代价和其中心位图可继续使用。
    template <int Words>
    void refreshFirstMoves(const Board::Geometry<Words> &geometry, const BoardState<Words> &boardState,
                          const Result<Words> &plans, const Pool<Words> &pool, int remaining, Estimate<Words> &result);

  private:
    template <bool WithChordCosts, int Words>
    void scanEstimate(const Board::Geometry<Words> &geometry, const BoardState<Words> &boardState,
                      const Result<Words> &plans, const Pool<Words> &pool, int remaining, Estimate<Words> &result);
    template <int Words> struct Workspace;
    template <int Words> Workspace<Words> &getWorkspace();
    template <int Words> struct Residual;
    template <int Words> struct Sweep;
};

template <int Words>
inline typename ClickPlans::Estimate<Words>::Bound ClickPlans::Estimate<Words>::bound(const SearchMoves::Step &move, int remaining, int rootMinimum) const {
    using Kind = Move::Kind;
    using Coverage = typename Result<Words>::Coverage;
    if (coverage == Coverage::Unavailable) return {remaining, false};
    if (move.kind == Kind::Open) {
        const bool optimal = opens.test(move.cell);
        const int clicks = remaining + !optimal;
        if (coverage == Coverage::Complete) return {clicks, true};
        return {std::min(clicks, rootMinimum + 1), optimal};
    }
    if (move.kind == Kind::Chord) return chordBound(move, remaining, rootMinimum);
    return {remaining, false};
}

} // 命名空间 mss::thrp
