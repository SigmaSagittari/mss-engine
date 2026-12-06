#pragma once

#include "core/datastructure/span.h"
#include "game/position.h"

namespace mss::winrate {

// 按根候选或单个深层局面选择可点格，并计算保留招法的数字结局与初值。
struct Selection {
    struct Candidate {
        probability::ObservedBoard::CellId cell;
        probability::Observe::Result observation;
        int linkedClears; // 假设该格为安可带出的必安格数，linkedClearsKnown 为真时有效。
        bool linkedClearsKnown;
    };

    struct Candidates {
        vector<Candidate> cells;
        long long nodes; // 本次筛选实际执行的 Observe 和条件概率分析次数。

        Candidates() : nodes(0) {}
    };

    struct Evaluation {
        struct Outcome {
            Position::Delta delta; // 属于本次使用的 positions。已撤回，保留切片供续搜。
            Position::ProbabilityResult probability; // 属于本次传入的分支概率池。
            long double chance, value; // 数字结局的概率及条件分数。
            int digit, knownSafe;
        };

        struct Move {
            probability::ObservedBoard::CellId cell;
            long double value, progressMultiplier;
            vectorPool<Outcome>::vector outcomes;
        };

        vector<Move> moves;
        vectorPool<Outcome> outcomes;
        long long nodes; // 本次实际执行的 Observe 和概率分析次数。

        Evaluation() : nodes(0) {}
    };

    // detected 为空时从普通候选筛选。coarse 为行优先的粗补偿，空时按原安全率筛选。
    void root(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
              const vector<probability::ObservedBoard::CellId> &detected, const Grid<long double> &coarse, Candidates &result);
    // 按指定格顺序取得观测，格号互异且可点。
    void requested(const Position::State &position, const Position::Pool &positions, const Position::ProbabilityResult &probability,
                   const vector<probability::ObservedBoard::CellId> &cells, Candidates &result);
    // 按候选原顺序估值。根概率来自 positions，分支概率追加到 children。
    void evaluateRoot(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                      const Candidates &candidates, probability::Probability::Pool &children, Evaluation &result);
    // 在一个子局面上依既有次序筛选、剪枝和估值，覆写 result。必安时只评一格。
    // 返回前恢复输入局面。保留后续展开使用的增量与概率切片。
    void deep(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
              const probability::Probability::Pool &probabilities, probability::Probability::Pool &children, int width, Evaluation &result);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    enum class Range { First, Second, Fallback };
    bool offEdgeCandidate(const probability::ObservedBoard::Result &board, probability::ObservedBoard::CellId cell);
    bool isDead(const probability::Observe::Result &observation);
    bool interchangeable(const Position::State &position, const Position::ProbabilityResult &probability,
                         const probability::Probability::Pool &probabilities, probability::ObservedBoard::CellId lhs, probability::ObservedBoard::CellId rhs);
    template <bool Root, typename Cell>
    void collect(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                 const probability::Probability::Pool &probabilities, const vector<probability::ObservedBoard::CellId> &detected,
                 const Grid<long double> &coarse, vector<Cell> &cells, long long &nodes);
    template <typename Cell, typename FrontierCell>
    int condition(Position::State &position, Position::Pool &positions, Candidate &candidate,
                  span<Cell> following, Range lastRange, int knownSafe, const vector<FrontierCell> &frontier,
                  probability::Probability::Pool &children, vector<probability::ObservedBoard::Delta::Change> &changes);
    template <typename FrontierCell>
    void frontier(const Position::State &position, const Position::ProbabilityResult &probability,
                  const probability::Probability::Pool &probabilities, vector<FrontierCell> &cells, int &knownSafe);
    bool evaluate(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                  const Candidate &candidate, bool prune, long double floor, probability::Probability::Pool &children,
                  vector<probability::ObservedBoard::Delta::Change> &changes, vector<long double> &lowest, Evaluation &result);
};

} // 命名空间 mss::winrate
