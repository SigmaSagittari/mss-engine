#include "algo/winrate_engine/safe.h"

#include <algorithm>

namespace mss::winrate {

bool Safe::recommend(Position::State &position, Position::Pool &positions, vector<probability::ObservedBoard::CellId> &cells) {
    cells.clear();
    auto collect = [&](probability::ObservedBoard::CellId cell) { cells.push_back(cell); };
    position.basic.safeCells(collect);
    if (cells.size) return true;
    const Position::ProbabilityResult probability = Position().analyzeProbability(position, positions);
    if (Cancellation::Check().cancelled()) return false;
    Position().safeCells(position, probability, positions.probabilities, collect);
    return cells.size != 0;
}

bool Safe::analyze(Position::State &position, Position::Pool &positions, Result &result) {
    vector<probability::ObservedBoard::CellId> &cells = result.cells;
    cells.clear();
    auto collect = [&](probability::ObservedBoard::CellId cell) { cells.push_back(cell); };
    position.basic.safeCells(collect);
    const Position::ProbabilityResult probability = Position().analyzeProbability(position, positions);
    if (Cancellation::Check().cancelled()) return false;
    Position().safeCells(position, probability, positions.probabilities, collect);
    if (!cells.size) return false;
    std::sort(cells.data, cells.data + cells.size);
    return true;
}

} // 命名空间 mss::winrate
