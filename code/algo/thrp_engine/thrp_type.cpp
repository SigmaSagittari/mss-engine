#include "algo/thrp_engine/thrp_type.h"

#include "core/algorithm/neighbors.h"

namespace mss {

ThrPBoard::ThrPBoard(int rows, int cols, int mines, Neighbors *storage, bool rebuild)
    : rows(rows), cols(cols), mines(mines), cells(rows * cols), neighbors(storage) {
    if (!rebuild) return;
    for (int row = 0; row < rows; ++row) {
        for (int col = 0; col < cols; ++col) {
            Neighbors &nearby = storage[row * cols + col];
            nearby.count = 0;
            forEachAdjacent(row, col, rows, cols, [&](int y, int x) { nearby.cells[nearby.count++] = y * cols + x; });
        }
    }
}

template <int Words> ThrPGeometry<Words>::ThrPGeometry(const ThrPBoard &board, ThrPCells<Words> *storage)
    : board(board), adjacent(storage) {
    for (int cell = 0; cell < board.cells; ++cell) {
        ThrPCells<Words> mask;
        for (int neighbor : board.neighbors[cell].items()) mask.set(neighbor);
        storage[cell] = mask;
    }
}

template struct ThrPGeometry<2>;
template struct ThrPGeometry<4>;
template struct ThrPGeometry<8>;

} // 命名空间 mss
