#pragma once

#include "algo/thrp_engine/thrp_type.h"

namespace mss {

// 从对全部剩余雷图成立的事实证明可作为最优首招的招法。
struct ThrPMoveProof {
    template <int Words> struct Facts {
        ThrPCells<Words> mines; // 已确定为雷的格，可以只提供其中一部分。
        ThrPCells<Words> safe; // 已确定安全的格，可以只提供其中一部分。
        ThrPCells<Words> possibleZeros; // 覆盖全部可能的零格，允许保守扩大。
    };

    // 集合和 digits 均用行优先格号，digits 有 geometry.board.cells 个槽，只读取已揭格的数字。
    // facts 的结论必须对全部候选雷图成立。输入借用至返回；证优成功时返回该招，否则返回空招。
    template <int Words> ThrPMove prove(const ThrPGeometry<Words> &geometry, const ThrPView<Words> &view, const std::uint8_t *digits, const Facts<Words> &facts);
};

} // 命名空间 mss
