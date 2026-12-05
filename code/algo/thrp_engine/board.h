#pragma once

#include <cstdint>

#include "core/datastructure/bit_mask.h"
#include "core/datastructure/vector.h"

namespace mss::thrp {

// 矩形盘面的尺寸及邻域，格号按行优先排列。
struct Board {
    static constexpr int maxCells = 512; // 精确余击和策略搜索的盘面上限。

    // 八邻域只含盘面内其他格。cells 的前 count 项按行优先格号升序排列。
    // 招法的补旗和撤旗用同一顺序，bit i 对应 cells[i]，盘面外的位置不占位。
    struct Neighbors {
        int cells[8];
        std::uint8_t count;
    };

    int rows, cols, mines, cells;

    // rows、cols 为正，乘积不超过 maxCells，mines 在 0 至格数之间。邻域表按尺寸共享到程序退出。
    Board(int rows, int cols, int mines);
    const vector<Neighbors> &neighbors() const { return nearby; }

    template <int Words> struct Geometry;

  private:
    struct Table {
        struct Shape;
        const Shape &get(int rows, int cols) const;

      private:
        struct Storage;
        Storage &getTable() const;
    };

    Board(int rows, int cols, int mines, const Table::Shape &shape);
    const vector<Neighbors> &nearby;
};

// 用盘面格号置位，Words 取 2、4 或 8，盘面外各位保持为零。
template <int Words> using Cells = bitMask<Words>;

template <int Words> struct Board::Geometry {
    struct Component {
        Cells<Words> cells;
        Cells<Words> neighbors; // 全部分量格的八邻域并集，包含分量内彼此相邻的格。
    };

    const Board board;

    // Words * 64 须容纳整盘。返回的邻域掩码每格一项，与 Board::Neighbors 的格号一致。
    Geometry(int rows, int cols, int mines);
    const vector<Cells<Words>> &adjacent() const { return masks; }

    // cell 和 flags 使用当前盘面的格号，返回按原邻域顺序编码的旗位掩码。
    std::uint8_t neighborFlags(int cell, const Cells<Words> &flags) const;
    Cells<Words> neighborsOf(const Cells<Words> &cells) const;

    // 从非空 pending 移除并返回包含最小格号的八连通分量。
    Component takeComponent(Cells<Words> &pending) const;

  private:
    Geometry(int rows, int cols, int mines, const Table::Shape &shape);
    const vector<Cells<Words>> &masks;
};

template <int Words> struct BoardState {
    Cells<Words> revealed; // 已揭的安全格，数字由观测或给定雷图提供。
    Cells<Words> flags; // 玩家实际插旗的位置，允许错旗。

    bool operator==(const BoardState &) const = default;
};

template <int Words>
inline std::uint8_t Board::Geometry<Words>::neighborFlags(int cell, const Cells<Words> &flags) const {
    const Board::Neighbors &nearby = board.neighbors()[cell];
    unsigned int mask = 0;
    for (int i = 0; i < nearby.count; ++i) mask |= flags.test(nearby.cells[i]) << i;
    return mask;
}

template <int Words>
inline Cells<Words> Board::Geometry<Words>::neighborsOf(const Cells<Words> &cells) const {
    Cells<Words> neighbors;
    cells.forEachSetBit([&](int cell) { neighbors |= masks[cell]; });
    return neighbors;
}

template <int Words>
inline typename Board::Geometry<Words>::Component Board::Geometry<Words>::takeComponent(Cells<Words> &pending) const {
    Component result;
    Cells<Words> frontier;
    frontier.set(pending.firstSetBit());
    do {
        pending &= ~frontier;
        result.cells |= frontier;
        const Cells<Words> near = neighborsOf(frontier);
        result.neighbors |= near;
        frontier = near & pending;
    } while (frontier.any());
    return result;
}

} // 命名空间 mss::thrp
