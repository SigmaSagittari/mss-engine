#pragma once

#include "game/position.h"

namespace mss::winrate {

// 推导候选为雷时的局部链，并给出可优先处理的对半盲猜格。
struct FiftyFifty {
    struct Result {
        enum class Kind { None, Forced, Semi };
        Kind kind;
        vector<probability::ObservedBoard::CellId> cells; // 按格号升序。存在封闭的等概率死猜时只返回 Forced。

        Result() : kind(Kind::None) {}
    };

    // 覆写 result。probability 和 probabilities 对应输入局面，盘面保持原样。
    void detect(const Position::State &position, const Position::ProbabilityResult &probability,
                const probability::Probability::Pool &probabilities, int prefix, Result &result);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    template <typename Constraint, typename Adjacent>
    void propagate(const vector<Constraint> &constraints, const vector<Adjacent> &adjacent,
                   const vector<unsigned long long> &active, Grid<unsigned long long> &mines, Grid<unsigned long long> &safes);
};

} // 命名空间 mss::winrate
