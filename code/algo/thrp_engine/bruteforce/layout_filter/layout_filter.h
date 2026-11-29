#pragma once

#include "algo/thrp_engine/thrp_type.h"
#include "algo/probability_engine/basic/basic.h"
#include "core/datastructure/vector.h"

namespace mss {

struct ThrPFilterProgress {
    std::size_t analyzed;
    std::size_t eligible;
    std::size_t domCalls;
    std::uint64_t nodes;
};

template <int Words> struct ThrPLayoutFilter {
    struct Result {
        vector<ThrPLayout<Words>> layouts;
        std::size_t domCalls;
        std::uint64_t nodes;

        Result() : domCalls(0), nodes(0) {}
    };

    // basic 由 board 推得，且盘面已有至少一种合法摆法。
    void select(const ThrPGeometry<Words> &geometry, const ObservedBoard::Result &board, const Basic::Result &basic, const ThrPView<Words> &view, int spent, int minThrPPercent,
                std::uint64_t memoryBytes, Result &result, ThrPObserver<ThrPFilterProgress> progress = {});

  private:
    int threeBV(const ThrPGeometry<Words> &geometry, const ThrPCells<Words> &mines);
};

} // 命名空间 mss
