#pragma once

#include <algorithm>
#include <cstdint>
#include <iterator>

#include "core/datastructure/span.h"

namespace mss {

// 提供按盘面难度选用的 Ceff 只读评分表。
struct Ceff {
    struct Point {
        int percent;
        long double score;
    };

    // 输入为有效盘面尺寸和雷数。返回进程内有效的只读视图，按效率百分数升序排列。
    span<const Point> table(int rows, int cols, int mines) {
        // Minesweeper Online 各难度的效率系数，百分比分数按小数存储。
        static constexpr Point beginner[] = {
            {100, 0.0015L}, {105, 0.002L}, {110, 0.003L}, {115, 0.005L}, {120, 0.007L}, {125, 0.01L},
            {130, 0.015L}, {135, 0.02L}, {140, 0.03L}, {145, 0.05L}, {150, 0.07L}, {155, 0.1L},
            {160, 0.15L}, {165, 0.2L}, {170, 0.3L}, {180, 0.5L}, {190, 0.7L}, {200, 1.0L},
            {210, 2.0L}, {220, 5.0L}, {230, 15.0L}, {250, 60.0L}, {270, 300.0L}
        };
        static constexpr Point intermediate[] = {
            {100, 0.015L}, {105, 0.02L}, {110, 0.03L}, {115, 0.05L}, {120, 0.07L}, {125, 0.1L},
            {130, 0.15L}, {135, 0.2L}, {140, 0.3L}, {145, 0.5L}, {150, 0.7L}, {155, 1.0L},
            {160, 2.0L}, {165, 5.0L}, {170, 15.0L}, {175, 60.0L}, {180, 300.0L}, {190, 1500.0L}
        };
        static constexpr Point expert[] = {
            {100, 0.15L}, {105, 0.2L}, {110, 0.3L}, {115, 0.5L}, {120, 0.7L}, {125, 1.0L},
            {130, 2.0L}, {135, 5.0L}, {140, 15.0L}, {145, 60.0L}, {150, 300.0L}
        };
        const int height = std::min(rows, cols), width = std::max(rows, cols);
        if (height == 9 && width == 9 && mines == 10) return {beginner, std::size(beginner)};
        if (height == 16 && width == 30 && mines == 99) return {expert, std::size(expert)};
        if (belowEight(height, width, mines)) return {beginner, std::size(beginner)};
        return {intermediate, std::size(intermediate)};
    }

  private:
    // height 为短边，width 为长边。只匹配已确认难度低于 8 的配置。
    bool belowEight(int height, int width, int mines) {
        if (mines <= 0 || width > 100) return false;
        if (height < 4 || height * width < 40) return true;
        const int row = height - 4;
        if (row + 1 >= (int)std::size(deltaOffsets)) return false;
        const int firstWidth = std::max(height, (40 + height - 1) / height);
        const int begin = deltaOffsets[row], end = begin + width - firstWidth;
        if (end > deltaOffsets[row + 1]) return false;

        int limit = firstLimits[row];
        for (int i = begin; i < end; ++i)
            limit += (incrementBits[i / 8] >> (i % 8)) & 1;
        for (std::uint16_t i : doubleIncrements)
            if (begin <= i && i < end) ++limit;
        return mines <= limit;
    }

    // alldiffs.txt 的 < 8 雷数上限。短边 4 到 22，每个短边存起始上限及长边逐格增加时的增量。
    static constexpr unsigned char firstLimits[] = {14, 14, 14, 16, 18, 21, 24, 27, 29, 32, 34, 36, 39, 41, 43, 46, 48, 50, 53};
    static constexpr std::uint16_t deltaOffsets[] = {0, 90, 182, 260, 326, 382, 429, 470, 505, 535, 561, 583, 602, 618, 631, 641, 648, 653, 656, 657};
    // 每位表示上限是否增加一雷，增加两雷的位置再由 doubleIncrements 补一雷。
    static constexpr unsigned char incrementBits[] = {
        0xdb, 0xad, 0xaa, 0x24, 0x22, 0x84, 0x10, 0x04, 0x01, 0x81, 0x80, 0x7c, 0xef, 0x9a, 0x92, 0x44,
        0x44, 0x88, 0x10, 0x41, 0x08, 0x42, 0xd0, 0x7f, 0xb7, 0xaa, 0xa4, 0x88, 0x88, 0x84, 0x48, 0x88,
        0xf0, 0xbf, 0x5b, 0x95, 0x92, 0x24, 0x89, 0x44, 0xc4, 0xbf, 0xb7, 0xaa, 0x52, 0x4a, 0x92, 0xe4,
        0xff, 0x6d, 0xd5, 0x54, 0x2a, 0xe5, 0xbf, 0x5b, 0xab, 0xaa, 0xd2, 0xff, 0x6e, 0xab, 0x55, 0xff,
        0xde, 0xb6, 0xb5, 0xff, 0xee, 0xb6, 0xff, 0xef, 0xee, 0xbf, 0xef, 0xfd, 0xef, 0xff, 0xff, 0xff,
        0xff, 0xff, 0x01,
    };
    static constexpr std::uint16_t doubleIncrements[] = {184, 263, 326, 330, 382, 430, 505, 583, 632, 652, 653};
};

} // 命名空间 mss
