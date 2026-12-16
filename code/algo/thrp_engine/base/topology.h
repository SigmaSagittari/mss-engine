#pragma once

#include "core/assert.h"
#include "core/datastructure/span.h"
#include "core/datastructure/vector.h"
#include "game/position.h"

namespace mss::thrp {

// 全盘格号按行优先排列。邻格顺序严格沿用 forEachAdjacent，边角只计盘内格。
struct Topology {
    using CellId = probability::ObservedBoard::CellId;

    Topology() : rows_(0), cols_(0) {}

    // 尺寸未变时直接复用原邻接表。
    void reset(int rows, int cols);
    // 按动态存储预算重建；超预算保留旧表。release 归还该表占用的字节数。
    bool reset(int rows, int cols, std::uint64_t &memoryLeft);
    unsigned long long release();
    int rows() const { return rows_; }
    int cols() const { return cols_; }
    int cellCount() const { return (int)neighbors.size; }
    // 借用邻接表，重建后失效。返回序号即邻格掩码中的位号。
    span<const CellId> adjacent(CellId cell) const {
        assert_(0 <= cell && cell < cellCount(), "邻接表格号越界");
        const Neighbors &list = neighbors[cell];
        return {list.cells, list.count};
    }

  private:
    struct Neighbors {
        CellId cells[8];
        int count;
    };
    int rows_, cols_;
    vector<Neighbors> neighbors;
};

} // 命名空间 mss::thrp
