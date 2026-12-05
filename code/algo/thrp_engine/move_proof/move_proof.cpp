#include "algo/thrp_engine/move_proof/move_proof.h"

#include "algo/thrp_engine/board.h"
#include "algo/thrp_engine/move_proof/isolated_island.h"
#include "algo/thrp_engine/move_proof/local_check.h"

namespace mss::thrp {

Move MoveProof::prove(const Position::State &position, const Position::Pool &positions,
        const Position::ProbabilityResult &probability, const DynamicBitset &flags) {
    const int cells = position.board.cells.rows() * position.board.cells.cols();
    if (cells <= 128) return proveSized<2>(position, positions, probability, flags);
    if (cells <= 256) return proveSized<4>(position, positions, probability, flags);
    if (cells <= Board::maxCells) return proveSized<8>(position, positions, probability, flags);
    return {};
}

template <int Words>
Move MoveProof::proveSized(const Position::State &position, const Position::Pool &positions,
        const Position::ProbabilityResult &probability, const DynamicBitset &flags) {
    const probability::ObservedBoard::Result &board = position.board;
    const Board::Geometry<Words> geometry(board.cells.rows(), board.cells.cols(), board.totalMines);
    const int cells = geometry.board.cells;
    BoardState<Words> state{};
    flags.forEachSetBit([&](int cell) { state.flags.set(cell); });
    Cells<Words> mines, safe;
    // 危险：只填已揭格的数字，单招证优也只访问这些格。
    std::uint8_t digits[Words * 64];
    probability::ObservedBoard observed;
    probability::Probability solver;
    for (int cell = 0; cell < cells; ++cell) {
        const probability::ObservedBoard::CellState value = board.cells[0][cell];
        if (observed.isNumber(value)) {
            state.revealed.set(cell);
            digits[cell] = observed.numberValue(value);
        } else {
            const long double mine = solver.mineProbability(probability.boxes, positions.probabilities, cell, board, position.basic, position.structure);
            if (mine == 1.0L) mines.set(cell);
            else if (mine == 0.0L) safe.set(cell);
        }
    }
    const Move local = LocalCheck().prove(geometry, state, {digits, cells}, mines, safe, Cells<Words>(cells));
    if (local.kind != Move::Kind::None) return local;
    return IsolatedIsland().prove(geometry, state, mines, safe);
}

} // 命名空间 mss::thrp
