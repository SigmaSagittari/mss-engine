#pragma once

#include "core/datastructure/grid.h"
#include "core/datastructure/hash.h"
#include "core/datastructure/vector.h"

namespace mss::thrp {

// 效率盘生成器的输出结果（初级 / 中级 / 高级 / 通用路径共用）。
// 中途取消或未命中时，attempts、domCalls 与 nextSeed 仍然有效，可用于界面显示与续搜。
struct EffBoardResult {
    Grid<char> mines;    // 命中时为 0/1 雷图，未命中或中止时为空。
    vector<int> opening; // 最大零区的行优先格号（供界面高亮推荐开局，面积并列取首格最小者）；全盘无零格时为空。
    int threeBV;         // 命中盘面的 3BV。
    int dom;             // 命中盘面的精确最小击数；若贪心/局部改进已直接证明达标而未调用 DOM，则为 -1。
    U128 seed;           // 产生当前盘面的 128 位随机起点（取消重试或复现该盘用）。
    U128 nextSeed;       // 下一次继续搜索的 128 位随机起点。
    long long attempts;  // 本次搜索累计尝试的自然盘数。
    long long domCalls;  // 本次搜索累计调用精确 DOM 复核的次数。

    EffBoardResult() : threeBV(0), dom(-1), attempts(0), domCalls(0) {}
};

} // 命名空间 mss::thrp
