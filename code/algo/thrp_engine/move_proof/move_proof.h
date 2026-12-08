#pragma once

#include "algo/thrp_engine/move.h"
#include "core/datastructure/dynamic_bitset.h"
#include "game/position.h"

namespace mss::thrp {

// 先检查单招证优规则，再尝试独立孤岛。
struct MoveProof {
    // 标一开一可以先单开同一格，再按新信息决定是否付标旗的一击。
    bool dominatedChord(int addedFlags, int directReveals, bool removesFlags = false) const {
        return addedFlags == 1 && directReveals == 1 && !removesFlags;
    }

    // 观测、概率及池须对应同一有解盘面。flags 用盘面格号记录实旗。输入借用至返回。
    // 返回已证可作全局最优首招的单开或双击。无结论或超过 512 格时返回空招。
    Move prove(const Position::State &position, const Position::Pool &positions,
               const Position::ProbabilityResult &probability, const DynamicBitset &flags);

  private:
    template <int Words>
    Move proveSized(const Position::State &position, const Position::Pool &positions,
                    const Position::ProbabilityResult &probability, const DynamicBitset &flags);
};

} // 命名空间 mss::thrp
