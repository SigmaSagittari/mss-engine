#include "algo/thrp_engine/base/topology.h"

#include <limits>

#include "core/algorithm/neighbors.h"
#include "core/assert.h"

namespace mss::thrp {

void Topology::reset(int rows, int cols) {
    unsigned long long memoryLeft = ~0ULL;
    reset(rows, cols, memoryLeft);
}

unsigned long long Topology::release() {
    rows_ = cols_ = 0;
    return neighbors.release();
}

bool Topology::reset(int rows, int cols, unsigned long long &memoryLeft) {
    assert_(rows > 0 && cols > 0, "邻接表的行列数必须为正");
    if (rows == rows_ && cols == cols_) return true;
    assert_(rows <= (std::numeric_limits<int>::max)() / cols, "盘面格数超出格号范围");
    if (!neighbors.resize(rows * cols, memoryLeft)) return false;
    rows_ = rows;
    cols_ = cols;
    for (int row = 0; row < rows; ++row)
        for (int col = 0; col < cols; ++col) {
            Neighbors &list = neighbors[row * cols + col];
            list.count = 0;
            forEachAdjacent(row, col, rows, cols, [&](int y, int x) { list.cells[list.count++] = y * cols + x; });
        }
    return true;
}

span<const Topology::CellId> Topology::adjacent(CellId cell) const {
    assert_(0 <= cell && cell < cellCount(), "邻接表格号越界");
    const Neighbors &list = neighbors[cell];
    return {list.cells, list.count};
}

} // 命名空间 mss::thrp
