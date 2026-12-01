#pragma once

#include "algo/thrp_engine/thrp_type.h"
#include "core/datastructure/grid.h"

namespace mss {

// 在一张给定雷图上精确计算完成局面所需的最少剩余点击。
struct ThrPDom {
    // 预算不足时返回此值。其他结果为实际最少剩余点击，包含预算等号。
    static constexpr int overBudget = -1;

    struct Result {
        int clicks;
        bool searched; // 只有进入精确计算时，逐盘筛选才增加 DOM 调用次数。
    };

    // mines 和 view 使用 geometry 的格号，revealed 已揭且安全，flags 是玩家实插旗。
    // 输入借用至返回。余击超出预算时 clicks 为 overBudget，searched 表示是否进入精确计算。
    template <int Words> Result minimum(const ThrPGeometry<Words> &geometry, const ThrPCells<Words> &mines, const ThrPView<Words> &view, int budget);
    // mines 是最多 512 格的完整未揭雷图，每格 0 或 1，只借用至返回。
    // 返回预算内从空盘完成的最少点击数，超出预算返回 overBudget。
    int minimum(const Grid<char> &mines, int budget);

  private:
    template <int Words> struct Engine;
};

} // 命名空间 mss
