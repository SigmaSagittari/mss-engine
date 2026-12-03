#pragma once

#include "algo/thrp_engine/thrp_type.h"
#include "core/datastructure/dynamic_bitset.h"
#include "game/position.h"

namespace mss {

// 复现 David Hill 的 SafeEFF 在有必安格时选择单开或双击的规则。
struct JavaSafeEff {
    // 观测、概率及池须对应同一有解盘面。flags 用盘面格号记录实旗。
    // 返回单开、带补旗的双击，或在无可开必安格时返回空招。输入借用至返回。
    thrp::Move analyze(const Position::State &position, const Position::Pool &positions,
                 const Position::ProbabilityResult &probability, const DynamicBitset &flags);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    struct Selection;
    template <typename Apply> void determined(const Position::State &position, const probability::Probability::BoxResult &boxes,
                                              const Position::Pool &positions, long double target, Apply apply);
    int mark(const Position::State &position, const Position::Pool &positions, const probability::Probability::BoxResult &boxes,
             probability::ObservedBoard::Result &marked, vector<probability::ObservedBoard::CellId> &witnesses);
};

} // 命名空间 mss
