#pragma once

#include "algo/thrp_engine/thrp_type.h"
#include "core/datastructure/span.h"

namespace mss::thrp {

// 从对全部剩余雷图成立的事实证明可作为最优首招的招法。
struct MoveProof {
    template <int Words> struct Facts {
        Cells<Words> mines; // 已确定为雷的格，可以只提供其中一部分。
        Cells<Words> safe; // 已确定安全的格，可以只提供其中一部分。
        Cells<Words> possibleZeros; // 覆盖全部可能的零格，允许保守扩大。
    };

    // 只读取已揭格的 digits，数组须有本盘格数个槽。facts 必须对所有候选雷图成立。
    // 返回已证可作最优首招的单开或双击，规则无结论时返回空招。输入借用至返回。
    template <int Words> Move prove(const Board::Geometry<Words> &geometry, const BoardState<Words> &boardState,
                                    span<const std::uint8_t> digits, const Facts<Words> &facts);

  private:
    template <int Words> struct ChordProof;
};

} // 命名空间 mss::thrp
