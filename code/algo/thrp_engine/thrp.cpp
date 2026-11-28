#include "algo/thrp_engine/thrp.h"

#include "algo/thrp_engine/basic/java_safeeff.h"
#include "algo/thrp_engine/move_proof/move_proof.h"
#include "core/algorithm/neighbors.h"

namespace mss {

struct ThrP::Workspace {
    Combination::Pool combinations;
    Position::Pool position;
    ThrPLayoutFilter::Result filtered;

    Workspace() : position(combinations) {}
};

__declspec(noinline) ThrP::Workspace &ThrP::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

Position::CheckedResult ThrP::count(const ObservedBoard::Result &board) {
    Workspace &workspace = getWorkspace();
    Position::Pool &pool = workspace.position;
    pool.clear();
    return Position().analyzeChecked(board, pool, defaultPositionConfig, pool.probabilities);
}

ThrP::FilterResult ThrP::filterLayouts(const ObservedBoard::Result &board, const ThrPCells &flags, int spent, const FilterConfig &config) {
    const Position::CheckedResult checked = count(board);
    FilterResult result{Status::Exact, checked.totalWays, {}};
    if (checked.error != Position::CheckError::None) result.status = Status::InvalidBoard;
    else if (checked.totalWays > config.maxLayouts) result.status = Status::TooManyLayouts;
    else {
        ThrPView view{{}, flags};
        for (int cell = 0; cell < ThrPBoard::cells; ++cell)
            if (ObservedBoard().isNumber(board.cells[cell / ThrPBoard::side][cell % ThrPBoard::side])) view.revealed.set(cell);
        ThrPLayoutFilter().select(board, checked.result.basic, view, spent, config.minThrPPercent, config.jointMemory, result.filtered);
    }
    return result;
}

ThrP::Result ThrP::analyze(Position::CheckedResult &checked, Position::Pool &positions, const ThrPCells &flags, int spent,
                         const Config &config, ThrPObserver<Progress> progress) {
    constexpr int cells = ThrPBoard::cells, side = ThrPBoard::side;
    Result result{Status::Exact, Reason::None, Engine::None, {}, checked.totalWays, 0, 0, 0, {}};
    if (checked.error != Position::CheckError::None) {
        result.status = Status::InvalidBoard;
        return result;
    }

    Position::Result &position = checked.result;
    const ObservedBoard::Result &board = position.board;
    auto fallback = [&]() {
        if (config.fallback != Fallback::JavaSafeEff) return;
        const Position::ProbabilityResult probability = Position().analyzeProbability(position, positions);
        DynamicBitset paidFlags;
        paidFlags.resize(board.cells.rows() * board.cells.cols());
        flags.forEachSetBit([&](int cell) { paidFlags.set(cell); });
        const JavaSafeEff::Move suggested = JavaSafeEff().analyze(position, positions, probability, paidFlags);
        ThrPMove move;
        if (suggested.kind != JavaSafeEff::Move::Kind::None) {
            move = ThrPMove(suggested.kind == JavaSafeEff::Move::Kind::Open ? ThrPMove::Kind::Open : ThrPMove::Kind::Chord, suggested.cell);
            int index = 0;
            forEachAdjacent(suggested.cell / side, suggested.cell % side, side, side, [&](int y, int x) {
                if (suggested.flags & (1 << index)) move.addFlags.set(y * side + x);
                ++index;
            });
        }
        if (move.kind != ThrPMove::Kind::None) {
            result.move = move;
            result.engine = Engine::JavaSafeEff;
        }
    };
    ThrPView view{{}, flags};
    // 危险：证优只读取已揭格的数字。
    std::uint8_t digits[cells];
    for (int cell = 0; cell < cells; ++cell) {
        const int row = cell / side, col = cell % side;
        if (ObservedBoard().isNumber(board.cells[row][col])) {
            view.revealed.set(cell);
            digits[cell] = ObservedBoard().numberValue(board.cells[row][col]);
        }
    }
    if (spent < 100 * (cells - ThrPBoard::mines) / config.filter.minThrPPercent) {
        const Position::ProbabilityResult probability = Position().analyzeProbability(position, positions);
        ThrPMoveProof::Facts facts{{}, {}, ThrPCells(cells)};
        const ThrPCells hidden = ThrPCells(cells) & ~view.revealed;
        hidden.forEachSetBit([&](int cell) {
            const long double mine = Probability().mineProbability(probability.boxes, positions.probabilities, cell, position.board,
                                                                     position.basic, position.structure);
            if (mine == 1.0L) facts.mines.set(cell);
            else if (mine == 0.0L) facts.safe.set(cell);
        });
        result.move = ThrPMoveProof().prove(view, digits, facts);
    }
    if (result.move.kind != ThrPMove::Kind::None) {
        result.reason = Reason::Proved;
        result.engine = Engine::MoveProof;
        if (config.moveOnlyIfProved) {
            result.status = Status::ProofOnly;
            return result;
        }
    }
    if (checked.totalWays > config.filter.maxLayouts) {
        result.status = Status::TooManyLayouts;
        if (result.move.kind == ThrPMove::Kind::None) fallback();
        return result;
    }

    ThrPLayoutFilter::Progress scanned{};
    progress({Progress::Phase::Enumeration, checked.totalWays, scanned, 0});
    auto reportFilter = [&](const ThrPLayoutFilter::Progress &state) {
        scanned = state;
        progress({Progress::Phase::Filtering, checked.totalWays, state, 0});
    };

    ThrPLayoutFilter::Result &filtered = getWorkspace().filtered;
    ThrPLayoutFilter().select(board, position.basic, view, spent, config.filter.minThrPPercent, config.filter.jointMemory, filtered, reportFilter);
    result.eligible = filtered.layouts.size;
    result.rootDomCalls = filtered.domCalls;
    result.rootNodes = filtered.nodes;
    auto reportSearch = [&](std::size_t queries) { progress({Progress::Phase::Search, checked.totalWays, scanned, queries}); };
    result.move = ThrPStrategy().solve(filtered.layouts, view, spent, result.move, config.filter.minThrPPercent, config.useCeff,
                                      config.maxQueries, result.strategy, reportSearch);
    if (result.strategy.exhausted) result.status = Status::QueryLimit;
    if (result.move.kind != ThrPMove::Kind::None && result.engine == Engine::None) {
        result.engine = Engine::BruteForce;
        if (result.strategy.reachedUpperBound) result.reason = Reason::Proved;
        else if (!result.strategy.exhausted) result.reason = Reason::Searched;
    }
    if (result.status == Status::QueryLimit && result.move.kind == ThrPMove::Kind::None) fallback();
    return result;
}

} // 命名空间 mss
