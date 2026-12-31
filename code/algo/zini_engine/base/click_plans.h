#pragma once

#include <cstdint>

#include "algo/zini_engine/base/move.h"
#include "core/algorithm/neighbors.h"
#include "core/datastructure/dynamic_bitset.h"
#include "game/position.h"

namespace mss::zini {

// 单开和双击共用的点击前沿。所有邻格掩码按 Neighbors::adjacent 的顺序编码。
struct ClickPlans {
    struct Frontier {
        DynamicBitset hidden;  // 尚未揭开的格，含实旗所在格。
        DynamicBitset centers; // 邻接未揭格的已揭数字。
    };

    struct Plan {
        Move move;
        std::uint8_t opened; // 双击直接揭开的邻格，不含零区展开。单开时为零。
    };

    // 借用同一局面的邻接表、前沿、观测和实旗，枚举期间须保持不变。
    struct Enumeration {
        Enumeration(const Neighbors &neighbors, const Frontier &frontier, const probability::ObservedBoard::Result &board,
                    const DynamicBitset &flags);
        // 逐一交付未揭格的单开和各中心所有符合数字且有格可开的双击计划。耗尽返回 false。
        // 只判操作合法性，安全性与剪枝由调用方判定。
        bool next(Plan &plan);

      private:
        const Neighbors &neighbors;
        const Frontier &frontier;
        const probability::ObservedBoard::Result &board;
        const DynamicBitset &flags;
        probability::ObservedBoard::CellId cell;
        int targetFlags;
        Move::Kind kind;
    };

    // 按当前观测覆写前沿。玩家旗不改变可见数字。
    void build(const Neighbors &neighbors, const probability::ObservedBoard::Result &board, Frontier &frontier);
    Plan open(probability::ObservedBoard::CellId cell);
    Move chordMove(int center, int target, int flagged);
    Plan plan(const Neighbors &neighbors, const DynamicBitset &revealed, const DynamicBitset &flags, const Move &move);
    // center 须在前沿中。目标旗均为未揭邻格，数量与中心数字一致，且至少留一格可开。
    Plan chord(const Neighbors &neighbors, const Frontier &frontier, const DynamicBitset &flags,
               probability::ObservedBoard::CellId center, std::uint8_t targetFlags);

  private:
    int nextCell(const DynamicBitset &cells, int first);
    int lowest(int mask, int count);
    int nextSubset(int hidden, int flags);
    void masks(span<const int> cells, const DynamicBitset &unopened, const DynamicBitset &flags, int &hidden, int &flagged);
    Plan makeChord(int center, int target, int hidden, int flagged);
};

} // 命名空间 mss::zini
