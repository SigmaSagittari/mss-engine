#pragma once

#include "algo/thrp_engine/dom/click_graph.h"

namespace mss::thrp_dom {

// 在点击图的前沿上求覆盖剩余安全格的最小点击数。
struct FrontierSolver {
    // model 按 DOM 扫掠顺序编号，覆盖区间使用候选下标，同一前沿最多 64 个活跃因子。
    // 借用 model 至返回。最少点击数在 allowance 内时返回该值，否则返回 -1。
    int compute(const ClickGraph &model, int allowance);

  private:
    static constexpr int maxCells = ThrPBoard::maxCells;
    static constexpr int signatureCapacity = (maxCells + 63) / 64;

    struct DomWord;
    class Signature;
    class ConnectivityPool;
    class FactorTable;
    struct ConnectivityTransition;
    struct FactorPlan;
    struct Dominance;
    struct Workspace;

    Workspace &getWorkspace();
    void makeFactorPlan(const ClickGraph &model, FactorPlan &plan);
};

} // 命名空间 mss::thrp_dom
