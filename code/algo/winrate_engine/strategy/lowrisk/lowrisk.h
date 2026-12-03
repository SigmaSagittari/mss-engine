#pragma once

#include "core/datastructure/span.h"
#include "game/position.h"

namespace mss::winrate {

// 按已算出的单格雷率推荐或评分。
struct LowRisk {
    struct Score {
        probability::ObservedBoard::CellId cell;
        long double safety;
    };

    // 覆写推荐，结果最多一格。同率时按既有 H/T 及格号规则选择。
    void recommend(const Position::State &position, const Position::ProbabilityResult &probability,
                   const probability::Probability::Pool &probabilities, vector<probability::ObservedBoard::CellId> &result);
    // 指定格按输入顺序评分。空 requested 时只评分自动推荐格。
    void score(const Position::State &position, const Position::ProbabilityResult &probability,
               const probability::Probability::Pool &probabilities, span<const probability::ObservedBoard::CellId> requested, vector<Score> &result);
  private:
    // 没有安全率大于零的可点格时，返回的 cell 为 -1。
    Score choose(const Position::State &position, const Position::ProbabilityResult &probability,
                 const probability::Probability::Pool &probabilities);
};

} // 命名空间 mss::winrate
