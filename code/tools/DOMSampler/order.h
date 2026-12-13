#pragma once

#include "core/datastructure/bit_mask.h"

#include <algorithm>

namespace mss::dom_sampler {

// 初始已知格是距离起点，余下格按曼哈顿距离、行优先格号排列。
struct Order {
    unsigned char cells[256];
    int count;

    // 每次从同一份初始信息重建。后续生成器新增的 Forced 格不加入 initial。
    void build(const bitMask<4> &initial) {
        int distance[256];
        for (int cell = 0; cell < 256; ++cell) {
            int value = initial.test(cell) ? 0 : 30;
            if (cell >= 16) value = std::min(value, 1 + distance[cell - 16]);
            if (cell % 16) value = std::min(value, 1 + distance[cell - 1]);
            distance[cell] = value;
        }
        int offsets[31]{};
        for (int cell = 255; cell >= 0; --cell) {
            int value = distance[cell];
            if (cell < 240) value = std::min(value, 1 + distance[cell + 16]);
            if (cell % 16 != 15) value = std::min(value, 1 + distance[cell + 1]);
            distance[cell] = value;
            if (value) ++offsets[value];
        }
        count = 0;
        for (int d = 1; d <= 30; ++d) {
            const int size = offsets[d];
            offsets[d] = count;
            count += size;
        }
        for (int cell = 0; cell < 256; ++cell)
            if (distance[cell]) cells[offsets[distance[cell]]++] = cell;
    }
};

} // 命名空间 mss::dom_sampler
