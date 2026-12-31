#pragma once

#include <compare>
#include <cstdint>

#include "game/game.h"

namespace mss::zini {

struct Move {
    enum class Kind { Open, Chord };

    Kind kind;
    probability::ObservedBoard::CellId cell; // 单开格或双击中心。
    // 仅双击使用，两掩码互斥，位号按 forEachAdjacent 的实际访问顺序。单开时均为零。
    std::uint8_t addFlags, removeFlags;

    // cell 为 -1 表示尚未选出招法，不能拿来回放。
    Move() : kind(Kind::Open), cell(-1), addFlags(0), removeFlags(0) {}
    Move(Kind kind, int cell, std::uint8_t add, std::uint8_t remove) : kind(kind), cell(cell), addFlags(add), removeFlags(remove) {}

    std::strong_ordering operator<=>(const Move &) const = default;
    // 本步新增的有效击数，双击计入调整实旗后首次使用的邻旗。
    int clicks(const Position::State &position) const;
    // 在产生该招的局面执行。Open 的目标格有实旗时先拔旗再单开，Chord 先按掩码调整实旗再双击。
    // 返回是否执行了单开或双击。
    bool apply(Game &game) const;
};

} // 命名空间 mss::zini
