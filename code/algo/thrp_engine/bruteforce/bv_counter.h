#pragma once

#include <algorithm>
#include "core/datastructure/vector.h"

namespace mss::thrp {

// 只保留与未扫描格相邻的格子。0 表示不再计费，1 表示暂计一击的数字，
// 其余值标识零区。遇零时退回被覆盖的数字及被合并的零区，每块只计一次。
struct BvCounter {
    using Word = unsigned long long;
    struct Step {
        struct Contact {
            int slot;
            bool last;
        };
        // 危险：project 先写 active，再只为活动格填 slot（无后续接触时为 -1）和前 count 项，避免逐格清零。
        int slot, count;
        Contact near[8];
        bool active;
    };

    // 同层统一重编号。布局表直接以这段标签和剩余雷位为键，无需单独缓存转移。
    int advance(const Step &s, int digit, Word *row, int width, vector<int> &labels) {
        int delta = digit >= 0;
        std::fill_n(labels.data, width + 2, 0);
        for (int j = 0; j < s.count; ++j) {
            const Step::Contact c = s.near[j];
            Word &old = row[c.slot];
            if (digit == 0 && old) {
                if (old == 1 || !labels[old]) --delta;
                if (old == 1) old = 0;
                else labels[old] = -1;
            } else if (digit > 0 && old > 1)
                delta = 0;
            if (c.last) old = 0;
        }
        int next = 2, merged = 0;
        for (int j = 0; j < width; ++j) {
            if (row[j] < 2) continue;
            int &label = labels[row[j]];
            if (label < 0) {
                if (!merged) merged = next++;
                label = merged;
            } else if (!label)
                label = next++;
            row[j] = label;
        }
        if (s.slot >= 0) row[s.slot] = digit == 0 ? (merged ? merged : next) : delta;
        return delta;
    }
};

} // 命名空间 mss::thrp
