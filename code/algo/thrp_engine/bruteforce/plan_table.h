#pragma once

#include <cstdint>

#include "core/cancellation.h"
#include "algo/zini_engine/base/topology.h"
#include "core/datastructure/dynamic_bitset.h"
#include "core/datastructure/vector_pool.h"

namespace mss::thrp {

// 每张雷图只保存预算内可行的中心组合。切片均属于本次暴搜的 Pool，随搜索销毁。
struct PlanTable {
    struct Pool {
        // 每份方案依次存单开、中心、旗位、各启动块。每组占分量字数个连续字。
        struct Plan {
            int offset, seeds;
        };
        struct Cell {
            int id, flags; // 中心的邻旗掩码偏移，非中心为 -1。
        };
        struct Region {
            vectorPool<Cell>::vector cells;
            vectorPool<Plan>::vector plans;
        };
        vector<std::uint64_t> masks;
        vectorPool<Cell> cells;
        vectorPool<Plan> plans;
        vectorPool<Region> regions;
        vectorPool<int> borders;
    };

    struct Result {
        enum class Coverage { Unbuilt, Complete, RootOptimum, Unavailable };
        Coverage coverage;
        int planCount;
        vectorPool<Pool::Region>::vector regions;
        vectorPool<int>::vector borders;

        Result() : coverage(Coverage::Unbuilt), planCount(0), regions{}, borders{} {}
    };

    struct Cost {
        int open, chord; // 相对当前最优余击多付的击数。双击费用包含必要的单开中心。
    };

    // digits 按原格号排列，负值为雷。optimum 和 budget 均为根余击，负预算表示不限。
    Result build(const zini::Topology &topology, const signed char *digits, const vector<int> &hidden,
                 const DynamicBitset &used, int optimum, int budget, Pool &pool);
    // 仅对完整表求子局面最少余击。若已超出根预算，结果只保证超过剩余预算。
    int minimum(const zini::Topology &topology, const signed char *digits, const DynamicBitset &revealed,
                const DynamicBitset &used, const Result &result, const Pool &pool);
    // 已知当前最优余击时，对所有首招一次计价。根最优表只在尚未亏击时使用。
    void estimate(const zini::Topology &topology, const signed char *digits, const DynamicBitset &revealed,
                  const DynamicBitset &used, const Result &result, const Pool &pool, Cost *costs);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    template <bool Cancellable, class Cells>
    Result::Coverage enumerate(Cancellation *task, const zini::Topology &topology, const signed char *digits, int &least, int slack,
                               span<const int> region, Cells &cells, Pool &pool, vectorPool<Pool::Plan>::vector &plans);
    template <bool Estimate, bool Cancellable>
    int scan(Cancellation *task, const zini::Topology &topology, const signed char *digits, const DynamicBitset &revealed,
             const DynamicBitset &used, const Result &result, const Pool &pool, Cost *costs);
};

} // 命名空间 mss::thrp
