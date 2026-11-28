#pragma once

#include <cstdint>
#include <type_traits>

#include "core/datastructure/bit_mask.h"

namespace mss {

struct ThrPBoard {
#if defined(MSS_THRP_INTERMEDIATE)
    static constexpr int side = 16;
    static constexpr int mines = 40;
#else
    static constexpr int side = 9;
    static constexpr int mines = 10;
#endif
    static constexpr int cells = side * side;
    using Cells = bitMask<(cells + 63) / 64>;

    const Cells *neighbors();
};
using ThrPCells = ThrPBoard::Cells;

struct ThrPView {
    ThrPCells revealed;
    ThrPCells flags;
};

struct ThrPMove {
    enum class Kind : std::uint8_t { None, Open, Unflag, Chord };

    Kind kind;
    int cell; // 空招时无格号。
    ThrPCells addFlags;
    ThrPCells removeFlags;

    ThrPMove() : kind(Kind::None), cell(-1) {}
    ThrPMove(Kind kind, int cell, ThrPCells addFlags = {}, ThrPCells removeFlags = {})
        : kind(kind), cell(cell), addFlags(addFlags), removeFlags(removeFlags) {}
    bool operator==(const ThrPMove &) const = default;
};

struct ThrPLayout {
    ThrPCells mines;
    std::uint8_t threeBV;
    std::uint8_t remaining;
};

// 同步调用借用回调函数；函数对象须活到本次调用返回。
template <typename T> struct ThrPObserver {
    ThrPObserver() : callback(nullptr), context(nullptr) {}
    template <typename F> requires (!std::is_same_v<F, ThrPObserver>)
    ThrPObserver(F &function) : callback([](void *self, const T &value) { (*(F *)self)(value); }), context(&function) {}
    ThrPObserver(const ThrPObserver &) = default;
    void operator()(const T &value) const { if (callback) callback(context, value); }

  private:
    void (*callback)(void *, const T &);
    void *context;
};

} // 命名空间 mss
