#pragma once

#include "algo/winrate_engine/strategy/anytime_search/selection/candidate.h"
#include "algo/winrate_engine/strategy/anytime_search/tree.h"

namespace mss::winrate {

struct LiteEval {
    struct Result {
        vector<AnytimeTree::Move> moves;
        long long nodes;
        int nextSlot; // 排名淘汰后，下次试算可复用的槽。

        Result() : nodes(0), nextSlot(0) {}
        void clear() {
            moves.clear();
            nodes = 0;
            nextSlot = 0;
        }
    };

    // 按与排序相同的顺序加上补偿后比较，避免减去补偿时舍入误剪同分招。
    struct Bound {
        long double floor, compensation;
        long double multiplier(long double progress) const { return 1.0L + progress * 0.001L; }
        bool below(long double value, long double progress) const;
    };

    bool terminal(const Position::State &position) const {
        return position.remainingSafe() <= 1 || position.board.totalMines == position.basic.mineSum;
    }

    // 当前候选在所有数字都取得满分时仍达不到入选下限，可跳过条件分析。
    bool belowBound(const Candidate::Move &candidate, const Bound &bound);
    // 成功时追加到当前结果。branches 为空时只计算分数，不保留任何结局。
    // 严格低于下限时撤回本招所有分支并返回 false。
    bool evaluate(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                  const Candidate::Move &candidate, const Bound &bound, AnytimeTree *branches, Result &result);
    // 保留补偿后前 width 招，释放被挤出排名的整招。
    void rank(Result &result, int width, const Grid<long double> &risk, AnytimeTree *branches);
};

} // 命名空间 mss::winrate
