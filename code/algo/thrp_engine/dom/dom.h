#pragma once

#include "algo/thrp_engine/thrp_type.h"
#include "core/datastructure/grid.h"

namespace mss {

// 在一张给定雷图上精确计算完成局面所需的最少剩余点击。
struct ThrPDom {
    struct Result {
        // Pruned 表示下界已证出超预算。OverBudget 表示精确计算排除了预算内的解。
        enum class Outcome { Found, OverBudget, Pruned };
        Outcome outcome;
        int clicks; // 仅 Found 时为精确余击，允许为 0。

        bool found() const { return outcome == Outcome::Found; }
        bool checkedExactly() const { return outcome != Outcome::Pruned; }
    };

    // mines 和 boardState 使用 board 的格号，revealed 已揭且安全，flags 是玩家实插旗。
    // budget 非负，包含所需的插拔旗。恰好用完预算也算求得。输入借用至返回。
    template <int Words> Result minimum(const thrp::Board &board, const thrp::Cells<Words> &mines, const thrp::BoardState<Words> &boardState, int budget);
    // 同一观测局面的精确余击。预算按拔掉错旗并逐格单开给足。
    template <int Words> int minimum(const thrp::Board &board, const thrp::Cells<Words> &mines, const thrp::BoardState<Words> &boardState);
    // mines 是最多 512 格的完整未揭雷图，行列为正，每格 0 或 1，只借用至返回。
    // 从空盘计击，budget 非负且含等号，点击包括插旗。
    Result minimum(const Grid<char> &mines, int budget);

  private:
    template <int Words> struct Workspace;
    template <int Words> Workspace<Words> &getWorkspace();
    template <int Words> Result minimumClosed(const Grid<char> &mines, int budget);
    template <int Words> struct GraphBuilder;
    template <int Words> struct Reduction;
};

template <int Words> inline int ThrPDom::minimum(const thrp::Board &board, const thrp::Cells<Words> &mines, const thrp::BoardState<Words> &boardState) {
    return minimum(board, mines, boardState, 2 * board.cells).clicks;
}

} // 命名空间 mss
