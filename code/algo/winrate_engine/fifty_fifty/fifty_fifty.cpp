#include "algo/winrate_engine/fifty_fifty/fifty_fifty.h"

#include "algo/winrate_engine/fifty_fifty/templates/semi.h"

namespace mss {

FiftyFiftyKind FiftyFifty::detect(vector<ObservedBoard::CellId> &cells, const Position::State &position, const Position::ProbabilityResult &probability,
                                 const Probability::Pool &probabilities, const Config &config) {
    return TemplateSemi().detect(cells, position, probability, probabilities, config.prefix);
}

void FiftyFifty::prepareRisk(TemplateLongTermRisk::Result &result, Position::State &position, Position::Pool &positions,
                             const Position::ProbabilityResult &probability, Probability::Pool &probabilities,
                             const Config &config, Grid<long double> *coarse) {
    TemplateLongTermRisk risk;
    if (coarse) {
        risk.update(result, position, probability, probabilities, config.coarsePrefix, config.coarseLimit);
        risk.coarse(*coarse, result, position, positions, probability, probabilities);
        if (config.prefix == config.coarsePrefix && config.eventLimit == config.coarseLimit) return;
    }
    risk.update(result, position, probability, probabilities, config.prefix, config.eventLimit);
}

} // 命名空间 mss
