#include "algo/thrp_engine/board.h"

#include <atomic>
#include <mutex>

#include "core/algorithm/neighbors.h"

namespace mss::thrp {

struct Board::Table::Shape {
    vector<Neighbors> neighbors;
    vector<Cells<2>> small;
    vector<Cells<4>> medium;
    vector<Cells<8>> large;

    template <int Words> const vector<Cells<Words>> &masks() const;
    void build(int rows, int cols);

  private:
    template <int Words> void fill(vector<Cells<Words>> &masks, int count);
};

template <int Words>
const vector<Cells<Words>> &Board::Table::Shape::masks() const {
    if constexpr (Words == 2) return small;
    else if constexpr (Words == 4) return medium;
    else return large;
}

template <int Words> void Board::Table::Shape::fill(vector<Cells<Words>> &masks, int count) {
    if (count > Words * 64) return;
    masks.resize(count);
    for (int cell = 0; cell < count; ++cell) {
        Cells<Words> &mask = masks[cell];
        mask = {};
        const Neighbors &near = neighbors[cell];
        for (int i = 0; i < near.count; ++i) mask.set(near.cells[i]);
    }
}

void Board::Table::Shape::build(int rows, int cols) {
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

struct Board::Table::Storage {
    struct Entry {
        Shape shape;
        std::atomic<bool> ready;

        Entry() : ready(false) {}
    };

    // 只为面积合法的 (rows, cols) 预留索引。各格在首次使用该尺寸时分配。
    static constexpr int shapes = [] {
        int count = 0;
        for (int row = 1; row <= Board::maxCells; ++row) count += Board::maxCells / row;
        return count;
    }();
    int offsets[Board::maxCells];
    Entry dimensions[shapes];
    std::mutex writer;

    Storage() {
        for (int row = 1, start = 0; row <= Board::maxCells; ++row) {
            offsets[row - 1] = start;
            start += Board::maxCells / row;
        }
    }
};

Board::Table::Storage &Board::Table::getTable() const {
    static Storage table;
    return table;
}

const Board::Table::Shape &Board::Table::get(int rows, int cols) const {
    Storage &table = getTable();
    Storage::Entry &entry = table.dimensions[table.offsets[rows - 1] + cols - 1];
    if (!entry.ready.load(std::memory_order_acquire)) {
        const std::lock_guard<std::mutex> lock(table.writer);
        if (!entry.ready.load(std::memory_order_relaxed)) {
            entry.shape.build(rows, cols);
            entry.ready.store(true, std::memory_order_release);
        }
    }
    return entry.shape;
}

Board::Board(int rows, int cols, int mines) : Board(rows, cols, mines, Table().get(rows, cols)) {}

Board::Board(int rows, int cols, int mines, const Table::Shape &shape)
    : rows(rows), cols(cols), mines(mines), cells(rows * cols), nearby(shape.neighbors) {}

template <int Words> Board::Geometry<Words>::Geometry(int rows, int cols, int mines)
    : Geometry(rows, cols, mines, Table().get(rows, cols)) {}

template <int Words> Board::Geometry<Words>::Geometry(int rows, int cols, int mines, const Table::Shape &shape)
    : board(rows, cols, mines, shape), masks(shape.masks<Words>()) {}

template struct Board::Geometry<2>;
template struct Board::Geometry<4>;
template struct Board::Geometry<8>;

} // 命名空间 mss::thrp
