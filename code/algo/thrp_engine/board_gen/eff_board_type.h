#pragma once

#include "core/datastructure/grid.h"
#include "core/datastructure/hash.h"
#include "core/datastructure/vector.h"

namespace mss::thrp {

// 单张命中效率盘的输出结果（初级 / 中级 / 高级 / 通用路径共用）。
struct EffBoardResult {
    Grid<char> mines;    // 命中时为 0/1 雷图。
    vector<int> opening; // 最大零区的行优先格号（供界面高亮推荐开局，面积并列取首格最小者）；全盘无零格时为空。
    int threeBV;         // 命中盘面的 3BV。
    int dom;             // 命中盘面的精确最小击数；若估算/贪心已直接证明达标而未调用 DOM，则为 -1。
    U128 seed;           // 产生当前盘面的 128 位随机起点（复现该盘用）。

    EffBoardResult() : threeBV(0), dom(-1) {}
};

} // 命名空间 mss::thrp
