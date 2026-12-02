#include "algo/thrp_engine/thrp_type.h"

#include "core/algorithm/neighbors.h"

#include <atomic>
#include <mutex>

namespace mss::thrp {

struct Board::Table {
    struct Shape {
        vector<Neighbors> neighbors;
        vector<Cells<2>> small;
        vector<Cells<4>> medium;
        vector<Cells<8>> large;
        std::atomic<bool> ready;

        Shape() : ready(false) {}

        template <int Words> const vector<Cells<Words>> &masks() const {
            if constexpr (Words == 2) return small;
            else if constexpr (Words == 4) return medium;
            else return large;
        }

        template <int Words> void fill(vector<Cells<Words>> &masks, int count) {
            if (count > Words * 64) return;
            masks.resize(count);
            for (int cell = 0; cell < count; ++cell) {
                Cells<Words> &mask = masks[cell];
                mask = {};
                const Neighbors &near = neighbors[cell];
                for (int i = 0; i < near.count; ++i) mask.set(near.cells[i]);
            }
        }

        void build(int rows, int cols) {
            const int count = rows * cols;
            neighbors.resize(count);
            for (int row = 0; row < rows; ++row)
                for (int col = 0; col < cols; ++col) {
                    Neighbors &near = neighbors[row * cols + col];
                    near.count = 0;
                    forEachAdjacent(row, col, rows, cols, [&](int y, int x) { near.cells[near.count++] = y * cols + x; });
                }
            fill(small, count);
            fill(medium, count);
            fill(large, count);
        }
    };

    // 只为面积合法的 (rows, cols) 预留索引。各格在首次使用该尺寸时分配。
    static constexpr int shapes = [] {
        int count = 0;
        for (int row = 1; row <= Board::maxCells; ++row) count += Board::maxCells / row;
        return count;
    }();
    int offsets[Board::maxCells];
    Shape dimensions[shapes];
    std::mutex writer;

    Table() {
        for (int row = 1, start = 0; row <= Board::maxCells; ++row) {
            offsets[row - 1] = start;
            start += Board::maxCells / row;
        }
    }

    const Shape &get(int rows, int cols) {
        Shape &shape = dimensions[offsets[rows - 1] + cols - 1];
        if (!shape.ready.load(std::memory_order_acquire)) {
            const std::lock_guard<std::mutex> lock(writer);
            if (!shape.ready.load(std::memory_order_relaxed)) {
                shape.build(rows, cols);
                shape.ready.store(true, std::memory_order_release);
            }
        }
        return shape;
    }
};

Board::Table &Board::getTable() const {
    static Table table;
    return table;
}

Board::Board(int rows, int cols, int mines)
    : rows(rows), cols(cols), mines(mines), cells(rows * cols), nearby(getTable().get(rows, cols).neighbors) {}

template <int Words> Board::Geometry<Words>::Geometry(int rows, int cols, int mines)
    : board(rows, cols, mines), masks(board.getTable().get(rows, cols).masks<Words>()) {}

template struct Board::Geometry<2>;
template struct Board::Geometry<4>;
template struct Board::Geometry<8>;

} // 命名空间 mss::thrp
