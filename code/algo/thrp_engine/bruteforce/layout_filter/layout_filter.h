#pragma once

#include "algo/thrp_engine/thrp_type.h"
#include "algo/probability_engine/basic/basic.h"
#include "core/datastructure/vector.h"

namespace mss {

// 枚举合法雷图并按最少余击筛出可达到目标 ThrP 的雷图。
struct ThrPLayoutFilter {
    struct Progress {
        std::size_t analyzed;
        std::size_t eligible;
        std::size_t domCalls;
        std::uint64_t nodes;
    };

    template <int Words> struct Result {
        vector<ThrPLayout<Words>> layouts;
        std::size_t domCalls;
        std::uint64_t nodes;

        Result() : domCalls(0), nodes(0) {}
    };

    // board、basic、view 与 geometry 必须来自同一有解盘面，minThrPPercent 为正整数百分数。
    // 覆写 result 中的可达标雷图、精确 DOM 调用数及联合筛选节点数。输入和进度回调借用至返回。
    template <int Words> void select(const ThrPGeometry<Words> &geometry, const ObservedBoard::Result &board, const Basic::Result &basic,
                                     const ThrPView<Words> &view, int spent, int minThrPPercent, std::uint64_t memoryBytes,
                                     Result<Words> &result, ThrPObserver<Progress> progress = {});

  private:
    template <int Words> int threeBV(const ThrPGeometry<Words> &geometry, const ThrPCells<Words> &mines);
};

} // 命名空间 mss
