#pragma once

#include <bit>
#include <cstdint>

#include "core/datastructure/bit_mask.h"

namespace mss::thrp {

// 效率盘生成器的共用二维位图工具（基于 core/datastructure/bit_mask.h）。
// 提供编译期边界掩码生成、3×3 闭邻域全加器计数、八连通零区泛洪，以及三种标准盘面的位图移位与膨胀：
// - 初级 9×9：Bits9（2 个 uint64_t，按行存低 81 位）
// - 中级 16×16：Bits16（4 个 uint64_t，每字正好 4 行）
// - 高级 16×30：16 个 unsigned（每行占 1 个字的低 30 位）
struct BoardBits {
    using Word = std::uint64_t;
    using Bits9 = bitMask<2>;
    using Bits16 = bitMask<4>;

    // 编译期按 (row, col) 谓词生成棋盘位掩码，彻底消除手算十六进制掩码。
    template <int Rows, int Cols, class Predicate>
    consteval bitMask<(Rows * Cols + 63) / 64> makeMask(Predicate predicate) {
        bitMask<(Rows * Cols + 63) / 64> mask;
        for (int r = 0; r < Rows; ++r)
            for (int c = 0; c < Cols; ++c)
                if (predicate(r, c)) mask.set(r * Cols + c);
        return mask;
    }

    // 3×3 闭邻域有 0..9 个置位格。one 和 two 为低两位，另两项分别表示总数至少为 4 和 8。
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

    template <class Bits>
    Bits floodOne(Bits &left, Bits &halo) {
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

    // 初级按行占低 81 位，第 8 行跨两个字。
    constexpr Bits9 shiftWest(Bits9 b) {
        constexpr Bits9 kNotRightEdge = BoardBits().makeMask<9, 9>([](int, int c) { return c < 8; });
        Bits9 out;
        out.word(0) = ((b.word(0) >> 1) | (b.word(1) << 63)) & kNotRightEdge.word(0);
        out.word(1) = (b.word(1) >> 1) & kNotRightEdge.word(1);
        return out;
    }

    constexpr Bits9 shiftEast(Bits9 b) {
        constexpr Bits9 kNotLeftEdge = BoardBits().makeMask<9, 9>([](int, int c) { return c > 0; });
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
        out.word(1) = ((b.word(1) << 9) | (b.word(0) >> 55)) & ((1u << 17) - 1);
        return out;
    }

    constexpr Bits9 expand(Bits9 b) {
        Bits9 vertical = shiftNorth(b) | b | shiftSouth(b);
        return vertical | shiftWest(vertical) | shiftEast(vertical);
    }

    constexpr Count3x3<Bits9> count3x3(Bits9 b) {
        return count3x3(shiftNorth(b), b, shiftSouth(b), [this](Bits9 v) { return shiftWest(v); },
                        [this](Bits9 v) { return shiftEast(v); });
    }

    // 中级每字 4 行，纵移需从相邻字补一行，横移只需屏蔽跨行的位。
    constexpr Word shiftColUp(Word w) {
        constexpr Word kNotLeftEdgeWord = BoardBits().makeMask<16, 16>([](int, int c) { return c > 0; }).word(0);
        return (w << 1) & kNotLeftEdgeWord;
    }

    constexpr Word shiftColDown(Word w) {
        constexpr Word kNotRightEdgeWord = BoardBits().makeMask<16, 16>([](int, int c) { return c < 15; }).word(0);
        return (w >> 1) & kNotRightEdgeWord;
    }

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
        return count3x3(northWord(b, i), b.word(i), southWord(b, i), [this](Word v) { return shiftColUp(v); },
                        [this](Word v) { return shiftColDown(v); });
    }

    // 统计第 i 个 4 行块内的四邻域相邻格对数（每条横向边与纵向边各计一次）。
    int adjacentPairsWord(const Bits16 &b, int i) {
        const Word w = b.word(i);
        return CountBits()(w & shiftColUp(w)) + CountBits()(w & northWord(b, i));
    }

    // 高级每行占一个字，只有低 30 位有效。
    enum : unsigned { kRowMask = (1u << 30) - 1, kSideMask = 1u | (1u << 29) };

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
        return count3x3(north, rows[y], south, shl, shr);
    }
};

} // 命名空间 mss::thrp
