#pragma once

#include <bit>
#include <cstdint>

#include "core/datastructure/bit_mask.h"

// ============================================================================
// 棋盘位运算公共工具（复用 core/datastructure/bit_mask.h，不新造通用 bitset）
//
// 三个标准难度的位图排布方式：
//   - 初级 9×9  （81  格）：Bits9  = bitMask<2>（2 个 uint64_t，低 81 位按行优先排布）
//   - 中级 16×16（256 格）：Bits16 = bitMask<4>（4 个 uint64_t，每字正好打包 4 行 × 16 列）
//   - 高级 16×30（480 格）：unsigned[16]（每行 1 个 uint32_t，低 30 位从左到右对应 0..29 列）
//
// 所有跨行防溢掩码与边角掩码均由 consteval 按 (row, col) 编译期生成，
// 编译器会折叠为单条立即数常量，零运行开销，且彻底消灭难以核对的十六进制魔数。
// ============================================================================

namespace mss::thrp::board_bits {

using Word = std::uint64_t;
using Bits9 = bitMask<2>;  // 初级 9×9（81 位，低 81 位有效，格号 = row * 9 + col）
using Bits16 = bitMask<4>; // 中级 16×16（256 位，每字 4 行，格号 = row * 16 + col）

// 编译期按 (row, col) 谓词生成棋盘位掩码，彻底消除手算十六进制掩码。
template <int Rows, int Cols, class Predicate>
consteval bitMask<(Rows * Cols + 63) / 64> makeMask(Predicate predicate) {
    bitMask<(Rows * Cols + 63) / 64> mask;
    for (int r = 0; r < Rows; ++r)
        for (int c = 0; c < Cols; ++c)
            if (predicate(r, c)) mask.set(r * Cols + c);
    return mask;
}

// ----------------------------------------------------------------------------
// 位并行 3×3 邻域计数器（全加器实现，初 / 中 / 高三档统一复用）
//
// 问题：给定一张 0/1 位图，对每个格子同时统计「以自己为中心的 3×3 闭邻域内共有几个 1」
//       （结果范围 0..9）。
//
// 算法原理（把 9 个比特相加拆成两级硬件全加器）：
//   1) 竖向相加（上、中、下 3 行）：
//        3 个 1-bit 相加 -> 结果在 0..3，用 2 位二进制表示：colHigh * 2 + colLow
//        colLow  = a ^ b ^ c
//        colHigh = (a & b) | (a & c) | (b & c)   （多数表决进位）
//   2) 横向相加（左、中、右 3 列）：
//        - 三个 colLow 相加  -> 得到总和第 0 位 one，以及向第 1 位的进位 carryLow
//        - 三个 colHigh 相加 -> 得到第 1 位部分和 sumHigh，以及向第 2 位的进位 carryHigh
//        - 合并进位：
//            two      = carryLow ^ sumHigh                   （总和第 1 位，权重 2）
//            atLeast4 = carryHigh | (carryLow & sumHigh)     （是否 >= 4，权重 4）
//            atLeast8 = carryHigh & carryLow & sumHigh       （是否 >= 8，权重 8）
//
// 计数 0..9 与四个位平面的真值表（核对 atLeast3/5/6/7 的化简）：
//   总和 | one  two  atLeast4  atLeast8
//    0   |  0    0      0         0
//    1   |  1    0      0         0
//    2   |  0    1      0         0
//    3   |  1    1      0         0   -> atLeast3 = atLeast4 | (one & two)
//    4   |  0    0      1         0   -> atLeast4
//    5   |  1    0      1         0   -> atLeast5 = atLeast8 | (atLeast4 & (one | two))
//    6   |  0    1      1         0   -> atLeast6 = atLeast8 | (atLeast4 & two)
//    7   |  1    1      1         0   -> atLeast7 = atLeast8 | (atLeast4 & one & two)
//    8   |  0    0      1         1   （注意：8/9 时 atLeast4 与 atLeast8 同为 1）
//    9   |  1    0      1         1
// ----------------------------------------------------------------------------
template <class T>
struct Count3x3 {
    T one, two, atLeast4, atLeast8;

    constexpr T atLeast3() const { return atLeast4 | (one & two); }
    constexpr T atLeast5() const { return atLeast8 | (atLeast4 & (one | two)); }
    constexpr T atLeast6() const { return atLeast8 | (atLeast4 & two); }
    constexpr T atLeast7() const { return atLeast8 | (atLeast4 & one & two); }
};

template <class T, class ShiftLeft, class ShiftRight>
constexpr Count3x3<T> count3x3(T north, T center, T south, ShiftLeft shiftLeft, ShiftRight shiftRight) {
    auto carry = [](T a, T b, T c) { return (a & b) | (a & c) | (b & c); };
    const T colLow = north ^ center ^ south;
    const T colHigh = carry(north, center, south);
    const T lowL = shiftLeft(colLow), lowR = shiftRight(colLow);
    const T highL = shiftLeft(colHigh), highR = shiftRight(colHigh);
    const T one = lowL ^ colLow ^ lowR;
    const T carryLow = carry(lowL, colLow, lowR);
    const T sumHigh = highL ^ colHigh ^ highR;
    const T carryHigh = carry(highL, colHigh, highR);
    return {one, carryLow ^ sumHigh, carryHigh | (carryLow & sumHigh), carryHigh & carryLow & sumHigh};
}

// ----------------------------------------------------------------------------
// 通用八连通区域泛洪（初 / 中级共用）
// 从 left 的最低置位格出发，反复向 8 邻域膨胀并与 left 取交，直到不再扩张。
// 返回该完整连通块，同时：
//   - halo 输出该连通块的 8 邻域闭膨胀（即「零区 + 零区边缘数字」）；
//   - left 扣除已提取的连通块。
// ----------------------------------------------------------------------------
template <class Bits, class Expand>
inline Bits floodOne(Bits &left, Bits &halo, Expand expand) {
    Bits region = left.lowestBit();
    for (;;) {
        halo = expand(region);
        Bits next = halo & left;
        if (!(next ^ region).any()) break;
        region = next;
    }
    left ^= region;
    return region;
}

// ============================================================================
// 初级 9×9（复用 bitMask<2>）
//
// 内存排布：格号 idx = row * 9 + col，共 81 位：
//   - word(0) 存 bit 0..63 （第 0..6 行完整 + 第 7 行第 0 列 = bit 63）
//   - word(1) 存 bit 0..16 （第 7 行第 1..8 列 + 第 8 行完整）
// 因为第 7 行横跨两个 64 位字：
//   - 横向移位 1 格需跨字借 1 位，并用列掩码抹掉「从行尾滚到下一行行首」的脏位；
//   - 纵向移位 1 行（9 格）需跨字借 9 位（55 = 64 - 9），并用 kAll 截断超出 81 位的溢出位。
// ============================================================================
namespace grid9 {

constexpr Bits9 kAll = makeMask<9, 9>([](int, int) { return true; });
constexpr Bits9 kBorder = makeMask<9, 9>([](int r, int c) { return r == 0 || r == 8 || c == 0 || c == 8; });
// 右移 1 位后，原 col=0 会落到上一行 col=8，故用 c<8 抹去；左移 1 位后，原 col=8 会落到下一行 col=0，故用 c>0 抹去。
constexpr Bits9 kNotRightEdge = makeMask<9, 9>([](int, int c) { return c < 8; });
constexpr Bits9 kNotLeftEdge = makeMask<9, 9>([](int, int c) { return c > 0; });

constexpr Bits9 shiftWest(Bits9 b) {
    Bits9 out;
    out.word(0) = ((b.word(0) >> 1) | (b.word(1) << 63)) & kNotRightEdge.word(0);
    out.word(1) = (b.word(1) >> 1) & kNotRightEdge.word(1);
    return out;
}

constexpr Bits9 shiftEast(Bits9 b) {
    Bits9 out;
    out.word(0) = (b.word(0) << 1) & kNotLeftEdge.word(0);
    out.word(1) = ((b.word(1) << 1) | (b.word(0) >> 63)) & kNotLeftEdge.word(1);
    return out;
}

constexpr Bits9 shiftNorth(Bits9 b) {
    Bits9 out;
    out.word(0) = (b.word(0) >> 9) | (b.word(1) << 55);
    out.word(1) = b.word(1) >> 9;
    return out;
}

constexpr Bits9 shiftSouth(Bits9 b) {
    Bits9 out;
    out.word(0) = b.word(0) << 9;
    out.word(1) = ((b.word(1) << 9) | (b.word(0) >> 55)) & kAll.word(1);
    return out;
}

constexpr Bits9 expand(Bits9 b) {
    Bits9 vertical = shiftNorth(b) | b | shiftSouth(b);
    return vertical | shiftWest(vertical) | shiftEast(vertical);
}

constexpr Count3x3<Bits9> count3x3(Bits9 b) {
    return board_bits::count3x3(shiftNorth(b), b, shiftSouth(b), shiftWest, shiftEast);
}

inline Bits9 load(const Word (&raw)[2]) {
    Bits9 out;
    out.word(0) = raw[0];
    out.word(1) = raw[1];
    return out;
}

} // 命名空间 grid9

// ============================================================================
// 中级 16×16（复用 bitMask<4>，每字严丝合缝打包 4 行 × 16 列）
//
// 内存排布：第 i 个 uint64_t（i = 0..3）存放第 4i..4i+3 行：
//   bit  0..15 -> row 4i   （col 0..15 从低位到高位）
//   bit 16..31 -> row 4i+1
//   bit 32..47 -> row 4i+2
//   bit 48..63 -> row 4i+3
//
// 因此在同一字内：
//   - 格 (r, c) 要读取正上方邻居 (r-1, c)：需把 bit 整体向高位搬 16 位（<< 16），
//     并把上一个字最底行（bit 48..63，即 >> 48）补进当前字的 bit 0..15；
//   - 格 (r, c) 要读取正下方邻居 (r+1, c)：需把 bit 整体向低位搬 16 位（>> 16），
//     并把下一个字最顶行（bit 0..15，即 << 48）补进当前字的 bit 48..63；
//   - 横向移位 1 格只需在单字内 << 1 / >> 1 并屏蔽跨行位，零跨字通信！
// ============================================================================
namespace grid16 {

constexpr Bits16 kBorder = makeMask<16, 16>([](int r, int c) { return r == 0 || r == 15 || c == 0 || c == 15; });
constexpr Bits16 kCorner = makeMask<16, 16>([](int r, int c) { return (r == 0 || r == 15) && (c == 0 || c == 15); });
// 4 行共用相同的每行 16 位列边界掩码：<<1 后屏蔽 col=0（c>0），>>1 后屏蔽 col=15（c<15）。
constexpr Word kNotLeftEdgeWord = makeMask<16, 16>([](int, int c) { return c > 0; }).word(0);
constexpr Word kNotRightEdgeWord = makeMask<16, 16>([](int, int c) { return c < 15; }).word(0);

constexpr Word shiftColUp(Word w) { return (w << 1) & kNotLeftEdgeWord; }
constexpr Word shiftColDown(Word w) { return (w >> 1) & kNotRightEdgeWord; }

constexpr Word northWord(const Bits16 &b, int i) {
    return (b.word(i) << 16) | (i > 0 ? (b.word(i - 1) >> 48) : Word{0});
}

constexpr Word southWord(const Bits16 &b, int i) {
    return (b.word(i) >> 16) | (i < 3 ? (b.word(i + 1) << 48) : Word{0});
}

constexpr Word expandWord(const Bits16 &b, int i) {
    const Word v = northWord(b, i) | b.word(i) | southWord(b, i);
    return v | shiftColUp(v) | shiftColDown(v);
}

constexpr Bits16 expand(const Bits16 &b) {
    Bits16 out;
    for (int i = 0; i < 4; ++i) out.word(i) = expandWord(b, i);
    return out;
}

constexpr Count3x3<Word> count3x3Word(const Bits16 &b, int i) {
    return board_bits::count3x3(northWord(b, i), b.word(i), southWord(b, i), shiftColUp, shiftColDown);
}

// 统计第 i 个 4 行块内的四邻域相邻格对数（每条横向边与纵向边各计一次）。
inline int adjacentPairsWord(const Bits16 &b, int i) {
    const Word w = b.word(i);
    return CountBits()(w & shiftColUp(w)) + CountBits()(w & northWord(b, i));
}

inline Bits16 load(const Word (&raw)[4]) {
    Bits16 out;
    for (int i = 0; i < 4; ++i) out.word(i) = raw[i];
    return out;
}

inline void store(const Bits16 &b, Word (&raw)[4]) {
    for (int i = 0; i < 4; ++i) raw[i] = b.word(i);
}

} // 命名空间 grid16

// ============================================================================
// 高级 16×30（16 个 uint32_t 行位图，每行低 30 位有效，高 2 位恒为 0）
// 因为每行独占一个 uint32_t，左右移位天然不会跨行，只需与 kRowMask 取交截断第 30 位。
// ============================================================================
namespace grid30 {

constexpr unsigned kRowMask = (1u << 30) - 1;
constexpr unsigned kSideMask = 1u | (1u << 29); // 左右两侧边（第 0 列与第 29 列）

constexpr unsigned spreadRow(unsigned row) { return (row | (row << 1) | (row >> 1)) & kRowMask; }

constexpr unsigned expandRow(const unsigned *rows, int y) {
    const unsigned north = y > 0 ? rows[y - 1] : 0u;
    const unsigned south = y < 15 ? rows[y + 1] : 0u;
    return spreadRow(north | rows[y] | south);
}

constexpr Count3x3<unsigned> count3x3Row(const unsigned *rows, int y) {
    const unsigned north = y > 0 ? rows[y - 1] : 0u;
    const unsigned south = y < 15 ? rows[y + 1] : 0u;
    // 调用方对最终结果会按 kRowMask 掩码，因此单行移位无需在全加器内部反复掩码。
    auto shl = [](unsigned x) { return x << 1; };
    auto shr = [](unsigned x) { return x >> 1; };
    return board_bits::count3x3(north, rows[y], south, shl, shr);
}

} // 命名空间 grid30

} // 命名空间 mss::thrp::board_bits
