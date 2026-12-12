#pragma once

#include "algo/thrp_engine/board.h"
#include "algo/thrp_engine/move.h"

namespace mss::thrp {

// 在能独立完成的必安区域内找全局最优策略可采用的首招。
struct IsolatedIsland {
    // mines、safe 分别为已证必雷、必安的格。state 使用原盘行优先格号和玩家实旗。
    // 跳过超过 32 格或剪枝后动作多于 16 个的岛。无结论时返回空招。
    template <int Words>
    Move prove(const Board::Geometry<Words> &geometry, const BoardState<Words> &state,
               const Cells<Words> &mines, const Cells<Words> &safe);

    template <int Words, typename Callback>
    void forEachClosed(const Board::Geometry<Words> &geometry, Cells<Words> pending,
                       const Cells<Words> &uncertain, Callback visit) {
        while (pending.any()) {
            Cells<Words> island, layer;
            layer.set(pending.firstSetBit());
            bool closed = true;
            do {
                island |= layer;
                pending &= ~layer;
                const Cells<Words> near = geometry.neighborsOf(layer);
                const Cells<Words> rings = near | geometry.neighborsOf(near);
                closed &= !(rings & uncertain).any();
                layer = rings & pending;
            } while (layer.any());
            if (closed) visit(island);
        }
    }

  private:
    template <int Words> struct Workspace;
    template <int Words> Workspace<Words> &getWorkspace();

    template <int Words>
    Move solveIsland(const Board::Geometry<Words> &geometry, const BoardState<Words> &state,
                     const Cells<Words> &mines, const Cells<Words> &island, int &saving);
};

} // 命名空间 mss::thrp
