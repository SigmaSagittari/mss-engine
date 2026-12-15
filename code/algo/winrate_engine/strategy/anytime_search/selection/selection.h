#pragma once

#include "algo/winrate_engine/strategy/anytime_search/selection/lite_eval.h"

namespace mss::winrate {

struct Selection {
    struct Candidates {
        vector<Candidate::Move> cells;
        Candidate::Frontier frontier; // 本批原盘前沿，供通过估值上界的新招计算关联必安数。
        long long nodes; // 本次筛选实际执行的 Observe 和条件概率分析次数。

        Candidates() : nodes(0) {}
    };

    // detected 为空时从普通候选筛选。coarsePrefix 为零时按原安全率筛选，风险池限本盘复用。
    void root(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
              const vector<probability::ObservedBoard::CellId> &detected, int coarsePrefix, LongTermRisk::Pool &riskPool, Candidates &result);
    // 按指定格顺序取得观测，格号互异且未揭。确定雷直接记为必爆。
    void requested(const Position::State &position, const Position::Pool &positions, const Position::ProbabilityResult &probability,
                   const vector<probability::ObservedBoard::CellId> &cells, Candidates &result);
    // 根概率来自 positions，branches 为空指针时只估值。risk 为空时无补偿。
    // 自动首招按补偿后的分数保留前 width 招，指定格传 0，全部按输入顺序保留。
    void evaluateRoot(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                      const Candidates &candidates, AnytimeTree *branches, int width, const Grid<long double> &risk, LiteEval::Result &result);
    // 在一个子局面上依既有次序筛选、剪枝和估值，覆写 result。必安时只评一格。
    // 返回前恢复输入局面。branches 指向保留分支的搜索树。
    void deep(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
              const probability::Probability::Pool &probabilities, AnytimeTree *branches, int width, LiteEval::Result &result);

  private:
    template <bool Root, typename Accept>
    void filter(const Position::State &position, const Position::ProbabilityResult &probability,
                const probability::Probability::Pool &probabilities, Candidate::List &list,
                vector<probability::ObservedBoard::CellId> &accepted, bool detected, long long &nodes, Accept &&accept);
    void evaluate(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                  Candidate::Move &candidate, const Candidate::Frontier &frontier, span<Candidate::Cell> later,
                  AnytimeTree *branches, int width, const Grid<long double> &risk, LiteEval::Result &result);
    struct Workspace;
    Workspace &getWorkspace();
};

} // 命名空间 mss::winrate
