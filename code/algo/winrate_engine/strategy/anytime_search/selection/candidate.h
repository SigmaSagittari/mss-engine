#pragma once

#include "algo/winrate_engine/long_term_risk/long_term_risk.h"
#include "core/datastructure/span.h"
#include "game/position.h"

namespace mss::winrate {

struct Candidate {
    enum class Range { First, Second, Fallback };
    struct Cell {
        probability::ObservedBoard::CellId cell;
        long double mine;
        bool preferred;
        Range range;
        bool removed;
    };
    // 支配分析要用完整前沿，含已从可点候选中排除的格。
    struct Frontier {
        struct Entry { probability::ObservedBoard::CellId cell; long double mine; };
        vector<Entry> cells;
        int knownSafe; // Basic 推得的未揭必安格数，排除外部指定的必安格。

        Frontier() : knownSafe(0) {}
        // 深层若有必安格，只返回最小格号。其他情况加载完整前沿并返回盘面格数。
        probability::ObservedBoard::CellId load(const Position::State &position, const Position::ProbabilityResult &probability,
                                                const probability::Probability::Pool &probabilities, bool deep);
    };

    struct Move {
        probability::ObservedBoard::CellId cell;
        probability::Observe::Result observation;
        int linkedClears; // 假设该格为安可带出的必安格数，linkedClearsKnown 为真时有效。
        bool linkedClearsKnown;
    };

    struct List {
        vector<Cell> cells;
        // 根筛选寻找最低雷率活格时已有的观测。非空时按格号查下标，负数表示未观察。
        vector<int> observationIndex;
        vector<probability::Observe::Result> observations;
    };

    // 生成按档次和雷率排序的候选并累计观测次数。根传本盘风险池，深层传空指针并只保留最小必安格（若有）。
    void collect(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                 const probability::Probability::Pool &probabilities, const vector<probability::ObservedBoard::CellId> &detected,
                 int coarsePrefix, LongTermRisk::Pool *riskPool, Frontier &frontier, List &list, long long &nodes);
    // 一次分析同时计算关联必安数和支配关系。只筛选时没有待比较格就推迟到估值。返回分析次数。
    int condition(Position::State &position, Position::Pool &positions, const Frontier &frontier,
                  Move &candidate, span<Cell> later, bool needLinkedClears);
    bool isDead(const probability::Observe::Result &observation);
    bool interchangeable(const Position::State &position, const Position::ProbabilityResult &probability,
                         const probability::Probability::Pool &probabilities, probability::ObservedBoard::CellId lhs, probability::ObservedBoard::CellId rhs);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    bool offEdgeCandidate(const probability::ObservedBoard::Result &board, probability::ObservedBoard::CellId cell);
    void filterComponents(const Position::State &position, const Position::Pool &positions, bool allFreeMined, vector<Cell> &cells);
};

} // 命名空间 mss::winrate
