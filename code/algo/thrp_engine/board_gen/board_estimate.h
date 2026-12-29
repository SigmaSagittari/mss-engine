#pragma once

#include "algo/thrp_engine/base/ratio.h"
#include "core/datastructure/dynamic_bitset.h"
#include "core/datastructure/grid.h"
#include "core/datastructure/span.h"
#include "core/datastructure/vector.h"

namespace mss::thrp {

// 通用八方向贪心击数估算器：按 8 种扫盘顺序模拟打法，每步选局部净省击数最高的双击中心。
// 用于给任意尺寸盘面计算 3BV 和一个合法可实现的击数上界（上界 <= 预算即可直接证明达标，免去精确 DOM）。
struct BoardEstimate {
    struct Result {
        int threeBV; // 盘面 3BV。
        int clicks;  // 8 方向模拟得到的最小击数上界。
    };

    struct Scan {
        int threeBV;     // 盘面 3BV。
        int budget;      // 达到目标效率允许的最大击数。
        int first;       // 第 1 个扫描方向得到的击数上界。
        int best;        // 已跑方向中的最小击数上界。
        int sum;         // 已跑方向的击数总和（供高级后筛作特征；仅当所有方向均未达标时才跑满 8 方向）。
        int centreCount; // 写入 centres 的双击中心数量。
    };

    // 估算整盘 3BV 与最小击数上界（供神经网络训练采样使用）。
    // 沿 8 个方向依次模拟，一旦估算效率严格高于 target（threeBV / clicks > target）立即提前返回；
    // 整盘没有零格时直接按逐格单开返回 clicks = threeBV。
    Result estimate(const Grid<char> &mines, Ratio target);

    // 找盘专用的 8 方向快速估算与粗筛（效率达标含等号，即 clicks <= budget）。
    // - margin：允许估算击数超出 budget 多少击以内仍放行给后续局部改进或精确 DOM；0 表示仅放行已证明达标的盘。
    // - checkAll：为 true 时跳过中途经验淘汰，放行全部盘面（用于中级低门槛逐盘复核）。
    // - centres：传入非空缓冲（容量至少 rows * cols）时，按最佳方向的扫描顺序写出选中的双击中心格号。
    // 返回 true 表示通过粗筛，此时 scan 和最大零区 opening 有效（无零格时 opening 为空）；返回 false 表示淘汰。
    bool scan(const Grid<char> &mines, Ratio target, int margin, bool checkAll, span<unsigned short> centres,
              Scan &scan, vector<int> &opening);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    void prepare(int rows, int cols);
    template <class Layout>
    int measure(const Grid<char> &mines, Layout &layout);
    template <bool identity, class Layout>
    int simulate(Layout &layout, int direction, int threeBV, DynamicBitset *selected);
};

} // 命名空间 mss::thrp
