#include "algo/winrate_engine/strategy/lowrisk/lowrisk.h"

namespace mss::winrate {

LowRisk::Score LowRisk::choose(const Position::State &position, const Position::ProbabilityResult &probability,
                                const probability::Probability::Pool &probabilities) {
    const probability::Probability::BoxResult &boxes = probability.boxes;
    probability::ObservedBoard::CellId safest = -1;
    long double lowestRisk = 1.0L;
    auto consider = [&](probability::ObservedBoard::CellId cell, long double risk) {
        if (risk < lowestRisk) {
            lowestRisk = risk;
            safest = cell;
        }
    };
    boxes.frontierCells(probabilities, position.structure, consider);
    if (position.basic.unknownSum != 0 && boxes.tCellProbability < lowestRisk)
        consider(position.basic.firstT(), boxes.tCellProbability);
    return {safest, 1.0L - lowestRisk};
}

void LowRisk::recommend(const Position::State &position, const Position::ProbabilityResult &probability,
                        const probability::Probability::Pool &probabilities, vector<probability::ObservedBoard::CellId> &result) {
    result.clear();
    const Score best = choose(position, probability, probabilities);
    if (best.cell != -1) result.push_back(best.cell);
}

void LowRisk::score(const Position::State &position, const Position::ProbabilityResult &probability,
                    const probability::Probability::Pool &probabilities, const vector<probability::ObservedBoard::CellId> &requested,
                    Result &result) {
    result.moves.clear();
    result.recommended = -1;
    if (requested.size == 0) {
        const Score best = choose(position, probability, probabilities);
        if (best.cell != -1) {
            result.moves.push_back(best);
            result.recommended = 0;
        }
        return;
    }
    for (int i = 0; i < (int)requested.size; ++i) {
        const probability::ObservedBoard::CellId cell = requested[i];
        const long double risk = probability::Probability().mineProbability(probability.boxes, probabilities, cell, position.basic, position.structure);
        const long double safety = 1.0L - risk;
        result.moves.push_back({cell, safety});
        if (safety > 0 && (result.recommended < 0 || safety > result.moves[result.recommended].safety))
            result.recommended = i;
    }
}

} // 命名空间 mss::winrate
