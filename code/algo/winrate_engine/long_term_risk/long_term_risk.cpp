#include "algo/winrate_engine/long_term_risk/long_term_risk.h"

#include "algo/winrate_engine/long_term_risk/fifty_fifty/template_data.h"

namespace mss {

int LongTermRisk::templateCount() {
    return winrate::TemplateData().count();
}

void LongTermRisk::coarse(Position::State &position, Position::Pool &positions, int prefix, Pool &pool, Grid<long double> &result) {
    winrate::TemplateRisk().coarse(position, positions, prefix, pool, result);
}

void LongTermRisk::score(Position::State &position, Position::Pool &positions, const Config &config,
                         const vector<probability::ObservedBoard::CellId> &requested, Pool &pool, Grid<long double> &result) {
    winrate::TemplateRisk().score(position, positions, config, requested, pool, result);
}

void LongTermRisk::analyze(Position::State &position, Position::Pool &positions, probability::ObservedBoard::CellId cell,
                           const Config &config, Result &result) {
    winrate::TemplateRisk().analyze(position, positions, cell, config, result);
}

} // 命名空间 mss
