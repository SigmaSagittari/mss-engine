#pragma once

#include "algo/thrp_engine/base/ratio.h"
#include "core/datastructure/grid.h"
#include "core/datastructure/span.h"

namespace mss::thrp {

// 用一套能实际通关的打法给出击数上界。上界超出预算时，仍可能有更好的打法。
struct Astras_zini {
    struct Result {
        int threeBV;
        int clicks;
        int budget;
    };

    // strict 要求效率严格超过目标。extraClicks 只影响何时放弃改进，不改变达标预算。
    Result solve(const Grid<char> &mines, Ratio target, int extraClicks = 0, bool strict = false);
    // 每个 unsigned 存一行，最低位对应最左格，支持 1 到 32 列。
    Result solve(int cols, span<const unsigned> mines, Ratio target, int extraClicks = 0, bool strict = false);
    // 已知同一盘的 3BV 和预算时只求击数上界，省去重复统计。
    int solve(int cols, span<const unsigned> mines, int threeBV, int budget, int extraClicks = 0);

  private:
    struct Workspace;
    struct Table;
    Workspace &getWorkspace();
    const Table &getTable();
    template <bool Wide, class Layout, class Goal>
    Result search(int rows, int cols, const Layout &layout, Goal goal, int extraClicks, bool strict);
};

} // 命名空间 mss::thrp
