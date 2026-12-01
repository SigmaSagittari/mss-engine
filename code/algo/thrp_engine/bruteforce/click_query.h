#pragma once

#include "algo/thrp_engine/bruteforce/click_plans.h"
#include "core/datastructure/flat_hashtable.h"

namespace mss {

// 在一次策略搜索内缓存逐盘余击查询，并由可用方案推导首招下界。
struct ThrPClickQuery {
    static constexpr int overBudget = ThrPClickPlans::overBudget;
    static constexpr int limitReached = -2;

    template <int Words> struct Root {
        const ThrPView<Words> &view;
        int minimum; // 这张雷图在根局面的最少剩余点击。
        int budget;
        span<const ThrPCells<Words>> regions; // 同一次搜索的独立区域，顺序与 Cache::clear 的输入一致。
    };

    template <int Words> struct Request {
        ThrPView<Words> view;
        int budget;
        int exact; // 为 -1 时从计划或 DOM 求值。已证出的剩余点击也消耗首次查询额度。
        std::size_t limit;
    };

    template <int Words> struct Estimate {
        // 只有在使用可用方案估算后，才读取单击、双击集合。
        ThrPCells<Words> opens() const { return moves.opens; }
        ThrPCells<Words> chords() const { return moves.bestChords; }

      private:
        friend struct ThrPClickQuery;
        // 危险：无可用计划时省去逐格写入，estimate 只写 coverage；有计划时由 estimate 首次填充 moves。
        ThrPClickPlans::Estimate<Words> moves;
        ThrPClickPlans::Coverage coverage;
    };

    struct Bound {
        int clicks;
        bool exact; // 与本招的最低结算点击数合并后，可直接记为精确值。
    };

    template <int Words> struct Cache {
        Cache() : queried(0) {}

        // 开始同一组雷图的查询。boards 与 regions 顺序须与随后传入的编号和区域一致，输入仅借用至返回。
        void clear(const vector<ThrPStrategyBoard<Words>> &boards, span<const ThrPCells<Words>> regions);
        // 按雷图编号、已揭格和旗位统计首次查询，已有精确点击数的首次查询也计入。
        std::size_t queries() const { return queried; }
        // id 为 clear 时的雷图下标。仅表示已有方案，能否估算当前局面还取决于 estimate 的参数。
        bool canEstimate(int id) const { return plans[id].regions.count; }

      private:
        friend struct ThrPClickQuery;

        struct Key {
            ThrPView<Words> view;
            int layout;
            bool operator==(const Key &) const = default;
        };

        struct Hash {
            std::size_t operator()(const Key &key) const;
        };

        struct CachedEstimate {
            ThrPCells<Words> opens, bestChords, chordMask;
            vectorPool<std::uint16_t>::vector chordCosts; // 借用 Cache::chordCosts，清空缓存后失效。
            int remaining;
        };

        vector<ThrPClickPlans::Result<Words>> plans;
        ThrPClickPlans::Pool<Words> planPool;
        FlatHashTable<Key, int, Hash> distances;
        // 区域内雷位相同的雷图共用一个编号。
        vector<int> regionIds;
        FlatHashTable<Key, int, Hash> regionDistances;
        FlatHashTable<Key, std::uint32_t, Hash> estimateIndex;
        vector<CachedEstimate> estimates;
        vectorPool<std::uint16_t> chordCosts;
        std::size_t queried;
    };

    // id 是 cache 初始化时的雷图编号，layout、request 和 root 对应该雷图及其搜索根。
    // 返回预算内的精确余击，超预算返回 overBudget，首次查询额度耗尽返回 limitReached。输入只借用至返回。
    template <int Words> int minimum(const ThrPGeometry<Words> &geometry, Cache<Words> &cache, int id, const ThrPStrategyBoard<Words> &layout,
                                     const Request<Words> &request, const Root<Words> &root);
    // id、layout 和 view 属于此 cache 的同一次搜索。输入只借用至返回。
    // 无可用计划时 result 只供 bound 使用；读 opens 或 chords 须确认当前计划可用且未跳过根最优方案。
    template <int Words> void estimate(const ThrPGeometry<Words> &geometry, Cache<Words> &cache, int id, const ThrPStrategyBoard<Words> &layout,
                                       const ThrPView<Words> &view, int remaining, bool skipRootOptimum, Estimate<Words> &result);
    // estimate 来自该局面及剩余点击下界 remaining，rootMinimum 是同盘从搜索根开始的最少余击。
    // 返回以 move 开始的余击下界，以及和该招结算下界合并后能否视为精确。
    template <int Words> Bound bound(const Estimate<Words> &estimate, const ThrPMove &move, int remaining, int rootMinimum);

  private:
    template <int Words> int regionMinimum(const ThrPGeometry<Words> &geometry, Cache<Words> &cache, int id,
                                           const ThrPCells<Words> &mines, const ThrPView<Words> &view, span<const ThrPCells<Words>> regions);
};

} // 命名空间 mss
