#include "algo/zini_engine/base/three_bv.h"

#include "core/algorithm/neighbors.h"
#include "core/assert.h"
#include "core/compiler.h"
#include "core/datastructure/vector.h"

namespace mss::zini {

struct ThreeBV::Workspace {
    enum class Cell : unsigned char { Zero, Number, Covered };

    Grid<Cell> cells;
    vector<int> zeros;
};

MSS_NOINLINE ThreeBV::Workspace &ThreeBV::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

int ThreeBV::count(const Grid<char> &mines, const probability::ObservedBoard::Result *board, vector<int> *largest) {
    const int rows = mines.rows(), cols = mines.cols();
    using Cell = Workspace::Cell;
    Workspace &workspace = getWorkspace();
    Grid<Cell> &cells = workspace.cells;
    vector<int> &zeros = workspace.zeros;
    cells.resize(rows, cols, Cell::Zero);
    for (int row = 0; row < rows; ++row)
        for (int col = 0; col < cols; ++col) {
            if (!mines[row][col]) continue;
            cells[row][col] = Cell::Covered;
            forEachAdjacent(row, col, rows, cols, [&](int y, int x) {
                if (!mines[y][x]) cells[y][x] = Cell::Number;
            });
        }

    auto revealed = [&](int cell) { return !board || probability::ObservedBoard().isNumber(board->cells[0][cell]); };
    int count = 0;
    for (int cell = 0; cell < rows * cols; ++cell) {
        if (cells[0][cell] != Cell::Zero) continue;
        zeros.clear();
        zeros.push_back(cell);
        cells[0][cell] = Cell::Covered;
        bool complete = true;
        for (int i = 0; i < zeros.size; ++i) {
            const int zero = zeros[i];
            if (!revealed(zero)) complete = false;
            forEachAdjacent(zero / cols, zero % cols, rows, cols, [&](int y, int x) {
                if (cells[y][x] == Cell::Zero) zeros.push_back(y * cols + x);
                cells[y][x] = Cell::Covered;
            });
        }
        if (largest && zeros.size > largest->size) *largest = zeros;
        if (complete) ++count;
    }
    if (largest) return 0;
    // 未完成的零区也覆盖其边界数字。剩下的数字才各计一个 3BV。
    for (int cell = 0; cell < rows * cols; ++cell)
        if (cells[0][cell] == Cell::Number && revealed(cell)) ++count;
    return count;
}

int ThreeBV::threeBV(const Grid<char> &mines) { return count(mines, nullptr, nullptr); }

void ThreeBV::largestOpening(const Grid<char> &mines, vector<int> &opening) {
    opening.clear();
    count(mines, nullptr, &opening);
}

int ThreeBV::solvedThreeBV(const Grid<char> &mines, const probability::ObservedBoard::Result &board) {
    assert_(mines.rows() == board.cells.rows() && mines.cols() == board.cells.cols(), "雷图与观测尺寸不同");
    return count(mines, &board, nullptr);
}

} // 命名空间 mss::zini
