#pragma once

#include <cstdint>

#include "core/datastructure/bit_mask.h"
#include "core/datastructure/vector.h"

namespace mss::thrp {

// 各 ThrP 后端共用行优先格号、盘面几何、观测状态及招法。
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
    struct Table;
    Table &getTable() const;
    const vector<Neighbors> &nearby;
};

// 用盘面格号置位，Words 取 2、4 或 8，盘面外各位保持为零。
template <int Words> using Cells = bitMask<Words>;

template <int Words> struct Board::Geometry {
    const Board board;

    // Words * 64 须容纳整盘。返回的邻域掩码每格一项，与 Board::Neighbors 的格号一致。
    Geometry(int rows, int cols, int mines);
    const vector<Cells<Words>> &adjacent() const { return masks; }

    // cell 和 flags 使用当前盘面的格号，返回按原邻域顺序编码的旗位掩码。
    std::uint8_t neighborFlags(int cell, const Cells<Words> &flags) const;
    Cells<Words> neighborsOf(const Cells<Words> &cells) const;
    struct Component {
        Cells<Words> cells;
        Cells<Words> neighbors; // 全部分量格的八邻域并集，包含分量内彼此相邻的格。
    };

    // 从非空 pending 移除并返回包含最小格号的八连通分量。
    Component takeComponent(Cells<Words> &pending) const;

  private:
    const vector<Cells<Words>> &masks;
};

template <int Words> struct BoardState {
    Cells<Words> revealed; // 已揭的安全格，数字由观测或给定雷图提供。
    Cells<Words> flags; // 玩家实际插旗的位置，允许错旗。

    bool operator==(const BoardState &) const = default;
};

struct Move {
    // 单开、拔旗、双击的编号直接写入网页响应，空招写为 null。
    enum class Kind : std::uint8_t {
        None = 0, Open = 1, Unflag = 2, Chord = 3,
        // 仅用于非根策略搜索。单开在剩余雷图中必安全且为同一非零数字的未揭格，紧接着双击该格。
        // 根节点不会返回此招，其本质是数学剪枝。
        OpenAndChord = 4
    };

    Kind kind;
    // 双击的补旗、撤旗按 Board::Neighbors 编码；独立拔旗以 cell 为目标。
    std::uint8_t addFlags, removeFlags;
    int cell; // 行优先格号。默认空招用 -1，调用方通过 kind 判空。

    Move();
    Move(Kind kind, int cell, std::uint8_t addFlags = 0, std::uint8_t removeFlags = 0)
        : kind(kind), addFlags(addFlags), removeFlags(removeFlags), cell(cell) {}
    bool operator==(const Move &) const = default;
};

// 雷图筛选与随后策略搜索对外报告的累计统计。
struct LayoutStatistics {
    unsigned long long analyzed; // 已筛过的合法摆法数，联合筛选完成前为 0。
    unsigned long long eligible; // 已筛过的摆法中，能够达到目标的数量。
    unsigned long long domCalls; // 逐盘筛选中进入精确 DOM 求解的次数。
    unsigned long long nodes; // 联合筛选处理的中间状态数，回退到逐盘筛选时保留。
};

template <int Words> struct Layout {
    Cells<Words> mines;
    int threeBV; // 从空盘只用单开完成这张雷图的最少点击数。
    int remaining; // 已知雷图时，从当前搜索根完成盘面所需的最少余击。
};

// 一张确定的雷图及其数字。点击规划和招法推演共用行优先格号。
template <int Words> struct KnownLayout {
    static constexpr std::uint8_t mineDigit = 9; // digits 中真实雷位的编码，安全格存邻雷数 0 至 8。

    Cells<Words> mines;
    Cells<Words> zeros; // 周围没有雷的安全格，含已揭和未揭格。
    // 危险：批量保存雷图时省去尾部初始化。策略准备阶段写入本盘所有有效格，只能按本盘格号读取。
    std::uint8_t digits[Words * 64];
};

inline Move::Move() : Move(Kind::None, -1) {}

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
