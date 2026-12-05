#pragma once

#include "algo/thrp_engine/board.h"
#include "algo/thrp_engine/move.h"
#include "core/datastructure/span.h"

namespace mss::thrp {

// 检查单开或双击能否通过单招规则证优。
struct LocalCheck {
    // digits 须有本盘格数个槽，只读取已揭格。mines 和 safe 须对全部候选雷图成立。
    // possibleZeros 覆盖全部可能的零格，允许保守扩大。无结论时返回空招。
    template <int Words>
    Move prove(const Board::Geometry<Words> &geometry, const BoardState<Words> &state,
               span<const std::uint8_t> digits, const Cells<Words> &mines, const Cells<Words> &safe,
               const Cells<Words> &possibleZeros);

  private:
    template <int Words> struct ChordProof;
};

} // 命名空间 mss::thrp
