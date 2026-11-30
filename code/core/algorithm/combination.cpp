#include "core/algorithm/combination.h"

#include <atomic>
#include <cstdint>
#include <limits>
#include <mutex>

#include "core/assert.h"
#include "core/datastructure/vector.h"

namespace mss {

struct Combination::Table {
    static_assert(std::atomic<int>::is_always_lock_free);

    extendableVector<long double> values;
    std::atomic<int> maxN; // 已发布的最大行号，-1 表示尚未展开。
    std::mutex writer;

    Table() : maxN(-1) {}
};

MSS_NOINLINE Combination::Table &Combination::getTable() {
    static Table table;
    return table;
}

long double Combination::choose(int n, int k) {
    Table &table = getTable();
    if (table.maxN.load(std::memory_order_acquire) < n) extend(table, n);
    const std::uint64_t row = n;
    return table.values[(std::size_t)(row * (row + 1) / 2 + k)];
}

MSS_NOINLINE void Combination::extend(Table &table, int n) {
    const std::lock_guard<std::mutex> lock(table.writer);
    const int maxN = table.maxN.load(std::memory_order_relaxed);
    if (maxN >= n) return;

    const std::uint64_t rows = (std::uint64_t)n + 1;
    const std::uint64_t required = rows * (rows + 1) / 2;
    assert_(required <= (std::numeric_limits<std::size_t>::max)(), "二项式系数表的元素数超出地址范围");
    extendableVector<long double> &values = table.values;
    values.reserve((std::size_t)required);

    // 只追加能完整放入已分配分块的行，下一次缺行时才需要扩容。
    const std::uint64_t capacity = values.capacity();
    std::size_t offset = values.size();
    int row = maxN + 1;
    for (; (std::uint64_t)offset + row + 1 <= capacity; ++row) {
        values.push_back(1.0L);
        for (int column = 1; column < row; ++column)
            values.push_back(values[offset - row + column - 1] + values[offset - row + column]);
        if (row != 0) values.push_back(1.0L);
        offset += row + 1;
    }
    table.maxN.store(row - 1, std::memory_order_release);
}

} // 命名空间 mss
