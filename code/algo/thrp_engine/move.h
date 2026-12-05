#pragma once

#include <bit>
#include <cstdint>

namespace mss::thrp {

struct Move {
    // 单开、拔旗、双击的编号直接写入网页响应，空招写为 null。
    enum class Kind : std::uint8_t {
        None = 0, Open = 1, Unflag = 2, Chord = 3
    };

    Kind kind;
    // 双击的补旗、撤旗按 Board::Neighbors 编码，独立拔旗以 cell 为目标。
    std::uint8_t addFlags, removeFlags;
    int cell; // 行优先格号。默认空招用 -1，调用方通过 kind 判空。

    Move() : Move(Kind::None, -1) {}
    Move(Kind kind, int cell, std::uint8_t addFlags = 0, std::uint8_t removeFlags = 0)
        : kind(kind), addFlags(addFlags), removeFlags(removeFlags), cell(cell) {}
    bool operator==(const Move &) const = default;

    // 可执行的非空招法所需点击，包含插旗和拔旗。
    int clicks() const {
        if (kind != Kind::Chord) return 1;
        return 1 + std::popcount(addFlags) + std::popcount(removeFlags);
    }
};

} // 命名空间 mss::thrp
