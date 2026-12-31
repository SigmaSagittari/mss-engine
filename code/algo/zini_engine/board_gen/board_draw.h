#pragma once

#include <algorithm>
#include <bit>

#include "algo/zini_engine/board_gen/board_bits.h"
#include "core/datastructure/grid.h"
#include "core/datastructure/hash.h"

namespace mss::zini {

// 均匀随机发盘器（内部使用 xoshiro256++，由单盘 128 位种子经 splitmix64 展开）。
// 每次找盘只需保存 128 位起点即可支持分批续搜与取消后精确重试，并针对不同盘面尺寸提供专用的等概率布雷重载。
struct BoardDraw {
    const U128 seed; // 单盘的随机起点，命中时随雷图交给调用方。
    unsigned long long a, b, c, d;

    BoardDraw(U128 initial) : seed(initial), a(splitmix64(seed.lo)), b(splitmix64(seed.hi)),
        c(splitmix64(seed.lo + 0x9e3779b97f4a7c15ULL)), d(splitmix64(seed.hi + 0xd1b54a32d192ed03ULL)) {}

    unsigned long long next() {
        const unsigned long long value = std::rotl(a + d, 23) + a;
        const unsigned long long shift = b << 17;
        c ^= a;
        d ^= b;
        b ^= c;
        a ^= d;
        c ^= shift;
        d = std::rotl(d, 45);
        return value;
    }

    // 通用尺寸均匀布雷（Floyd 抽样）。要求传入的 grid 已清零。
    void deal(Grid<char> &grid, int mines) {
        // 每轮增加一个候选格，抽到已有雷时改选本轮新格。
        const unsigned count = grid.rows() * grid.cols();
        for (unsigned n = count - mines + 1; n <= count; ++n) {
            // 乘积高半部映射到 [0,n)，舍去多出来的低端余数，保证各格等概率。
            unsigned long long product = (unsigned)next() * (unsigned long long)n;
            while ((unsigned)product < n && (unsigned)product < (0U - n) % n)
                product = (unsigned)next() * (unsigned long long)n;
            unsigned cell = product >> 32;
            grid[0][grid[0][cell] ? n - 1 : cell] = 1;
        }
    }

    // 初级 9×9、10 雷位图均匀布雷。要求传入的 mines 为全零。
    void deal(BoardBits::Bits9 &mines) {
        // 每个随机数给六次落点。972 是 81 的整倍数，越界及重雷重抽。
        int left = 10;
        while (left) {
            unsigned long long bits = next();
            for (int j = 0; j < 6; ++j, bits >>= 10) {
                unsigned value = bits & 1023;
                if (value >= 972) continue;
                unsigned cell = value % 81;
                unsigned long long bit = 1ULL << (cell & 63);
                std::uint64_t &word = mines.word(cell >> 6);
                if (word & bit) continue;
                word |= bit;
                if (!--left) break;
            }
        }
    }

    // 中级 16×16、40 雷位图均匀布雷。要求传入的 mines 为全零。
    void deal(BoardBits::Bits16 &mines) {
        // 每个字节均匀指定一格。先落满 40 次，再按不同雷位的个数补齐重复的位置。
        for (int i = 0; i < 5; ++i) {
            unsigned long long bits = next();
            for (int j = 0; j < 8; ++j, bits >>= 8)
                mines.word((bits >> 6) & 3) |= 1ULL << (bits & 63);
        }
        int left = 40 - mines.popcount();
        while (left) {
            unsigned long long bits = next();
            for (int j = 0; j < 8; ++j, bits >>= 8) {
                std::uint64_t &word = mines.word((bits >> 6) & 3);
                unsigned long long bit = 1ULL << (bits & 63);
                if (word & bit) continue;
                word |= bit;
                if (!--left) break;
            }
        }
    }

    // 高级 16×30、99 雷行位图均匀布雷（函数内部自行清零 mines[0..15]）。
    void deal(unsigned (&mines)[16]) {
        std::fill_n(mines, 16, 0);
        // 每次取九位。四位行号，五位列号，舍去 30、31 列和重复位置。
        int left = 99;
        while (left) {
            unsigned long long bits = next();
            for (int j = 0; j < 7; ++j, bits >>= 9) {
                int col = bits & 31;
                if (col >= 30) continue;
                unsigned &row = mines[(bits >> 5) & 15];
                unsigned bit = 1U << col;
                if (row & bit) continue;
                row |= bit;
                if (!--left) break;
            }
        }
    }
};

} // 命名空间 mss::zini
