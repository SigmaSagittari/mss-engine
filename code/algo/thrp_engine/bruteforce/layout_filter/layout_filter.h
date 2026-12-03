#pragma once

#include "algo/probability_engine/basic/basic.h"
#include "algo/thrp_engine/thrp_type.h"
#include "core/datastructure/vector.h"

#include <functional>

namespace mss::thrp {

// 枚举合法雷图并按最少余击筛出可达到目标 ThrP 的雷图。
struct LayoutFilter {
    template <int Words> struct Result {
        vector<Layout<Words>> layouts; // 依约束枚举顺序保存的达标雷图，由结果持有。
        unsigned long long domCalls; // 本次精确 DOM 调用次数，口径同 LayoutStatistics。
        unsigned long long nodes; // 本次联合筛选中间状态数，口径同 LayoutStatistics。

        Result() : domCalls(0), nodes(0) {}
    };

    // 门槛为正整数百分数，jointMemoryBytes 为联合筛选的内存字节上限。覆写 result。如果只按全盘安全格数计算也已达不到目标，则直接返回空结果。
    // 联合筛选只在 9×9 且预算非零时尝试，完成前只更新节点数。其余情况按固定的枚举顺序逐盘筛选。
    // 输入和回调借用至返回，回调中不能重入同 Words 的筛选。
    template <int Words> void select(const Board::Geometry<Words> &geometry, const BoardState<Words> &boardState, int spent,
                                     const probability::ObservedBoard::Result &board, const probability::Basic::Result &basic, int minThrPPercent, unsigned long long jointMemoryBytes,
                                     Result<Words> &result, const std::function<void(const LayoutStatistics &)> &progress = {});

  private:
    struct Constraints;
    struct JointFilter;
    template <int Words> struct Workspace;
    template <int Words> Workspace<Words> &getWorkspace();
    template <int Words> struct Enumeration;
};

} // 命名空间 mss::thrp
