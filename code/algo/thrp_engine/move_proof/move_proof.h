#pragma once

#include "algo/thrp_engine/thrp_type.h"

namespace mss {

template <int Words> struct ThrPMoveProof {
    struct Facts {
        ThrPCells<Words> mines; // 已确定为雷的格，可以只提供其中一部分。
        ThrPCells<Words> safe; // 已确定安全的格，可以只提供其中一部分。
        ThrPCells<Words> possibleZeros; // 覆盖全部可能的零格，允许保守扩大。
    };

    // 集合和 digits 均用行优先格号，digits 有 geometry.board.cells 个槽，只读取已揭格的数字。
    // 证明首招可用于最优策略时返回该招，否则返回空招。
    ThrPMove prove(const ThrPGeometry<Words> &geometry, const ThrPView<Words> &view, const std::uint8_t *digits, const Facts &facts);
};

} // 命名空间 mss
