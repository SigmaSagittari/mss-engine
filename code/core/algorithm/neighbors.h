#pragma once

#include <cstdint>

#include "core/assert.h"
#include "core/datastructure/span.h"
#include "core/datastructure/vector.h"

namespace mss {

// 按左上、上、右上、左、右、左下、下、右下访问盘面内的真实邻格。
template <typename Callback> inline void forEachAdjacent(int row, int col, int rows, int cols, Callback &&callback) {
    for (int deltaRow = -1; deltaRow <= 1; ++deltaRow)
        for (int deltaCol = -1; deltaCol <= 1; ++deltaCol) {
            if (deltaRow == 0 && deltaCol == 0) continue;
            const int neighborRow = row + deltaRow;
            const int neighborCol = col + deltaCol;
            if (neighborRow < 0 || neighborRow >= rows || neighborCol < 0 || neighborCol >= cols) continue;
            callback(neighborRow, neighborCol);
        }
}

// 预计算的盘面邻接表，全盘格号按行优先排列，邻格顺序同 forEachAdjacent。
struct Neighbors {
    Neighbors() : rows_(0), cols_(0) {}

    // 尺寸未变时直接复用原邻接表。
    void reset(int rows, int cols);
    // 按动态存储预算重建；超预算保留旧表。release 归还该表占用的字节数。
    bool reset(int rows, int cols, std::uint64_t &memoryLeft);
    unsigned long long release();
    int rows() const { return rows_; }
    int cols() const { return cols_; }
    int cellCount() const { return (int)lists.size; }
    // 借用邻接表，重建后失效。返回序号即邻格掩码中的位号。
    span<const int> adjacent(int cell) const {
        assert_(0 <= cell && cell < cellCount(), "邻接表格号越界");
        const List &list = lists[cell];
        return {list.cells, list.count};
    }

  private:
    struct List {
        // 危险：reset 只写入实际邻格，adjacent 只借出前 count 项。
        int cells[8];
        int count;
    };
    int rows_, cols_;
    vector<List> lists;
};

} // 命名空间 mss
