#pragma once

#include "algo/thrp_engine/bruteforce/click_plans.h"
#include "core/datastructure/flat_hashtable.h"

namespace mss {

template <int Words> struct ThrPClickQuery {
  private:
    using Coverage = typename ThrPClickPlans<Words>::Coverage;

  public:
    static constexpr int overBudget = ThrPClickPlans<Words>::overBudget;
    static constexpr int limitReached = -2;

    struct Root {
        const ThrPView<Words> &view;
        int minimum; // 这张雷图在根局面的最少剩余点击。
        int budget;
        span<const ThrPCells<Words>> regions; // 同一次搜索的独立区域，顺序与 Cache::clear 的输入一致。
    };

    struct Request {
        ThrPView<Words> view;
        int budget;
        int exact; // 为 -1 时从计划或 DOM 求值。已证出的剩余点击也消耗首次查询额度。
        std::size_t limit;
    };

    struct Estimate {
        // 只有在使用可用方案估算后，才读取单击、双击集合。
        ThrPCells<Words> opens() const { return moves.opens; }
        ThrPCells<Words> chords() const { return moves.bestChords; }

      private:
        friend struct ThrPClickQuery;
        // 危险：无可用计划时省去逐格写入，estimate 只写 coverage；有计划时由 estimate 首次填充 moves。
        typename ThrPClickPlans<Words>::Estimate moves;
        Coverage coverage;
    };

    struct Bound {
        int clicks;
        bool exact; // 与本招的最低结算点击数合并后，可直接记为精确值。
    };

    struct Cache {
        Cache() : queried(0) {}

        void clear(const vector<ThrPStrategyBoard<Words>> &boards, span<const ThrPCells<Words>> regions);
        // 按雷图编号、已揭格和旗位统计首次查询，已有精确点击数的首次查询也计入。
        std::size_t queries() const { return queried; }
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

        vector<typename ThrPClickPlans<Words>::Result> plans;
        typename ThrPClickPlans<Words>::Pool planPool;
        FlatHashTable<Key, int, Hash> distances;
        // 区域内雷位相同的雷图共用一个编号。
        vector<int> regionIds;
        FlatHashTable<Key, int, Hash> regionDistances;
        FlatHashTable<Key, std::uint32_t, Hash> estimateIndex;
        vector<CachedEstimate> estimates;
        vectorPool<std::uint16_t> chordCosts;
        std::size_t queried;
    };

    int minimum(const ThrPGeometry<Words> &geometry, Cache &cache, int id, const ThrPStrategyBoard<Words> &layout, const Request &request, const Root &root);
    // 无可用计划时，结果只供 bound 使用；读 opens()/chords() 须有可用计划且未跳过根最优方案。
    void estimate(const ThrPGeometry<Words> &geometry, Cache &cache, int id, const ThrPStrategyBoard<Words> &layout, const ThrPView<Words> &view, int remaining,
                  bool skipRootOptimum, Estimate &result);
    Bound bound(const Estimate &estimate, const ThrPMove &move, int remaining, int rootMinimum);

  private:
    int regionMinimum(const ThrPGeometry<Words> &geometry, Cache &cache, int id, const ThrPCells<Words> &mines, const ThrPView<Words> &view, span<const ThrPCells<Words>> regions);
};

} // 命名空间 mss
