#include "algo/thrp_engine/thrp.h"

#include "algo/thrp_engine/basic/java_safeeff.h"
#include "algo/thrp_engine/move_proof/move_proof.h"
#include "core/compiler.h"

namespace mss {

template <int Words> struct ThrP::Workspace {
    // 危险：仅使用当前盘面的格号，analyzeSized 构造几何时填入对应邻格。
    ThrPBoard::Neighbors neighbors[Words * 64];
    ThrPCells<Words> adjacent[Words * 64];
    typename ThrPLayoutFilter<Words>::Result filtered;
};

template <int Words> MSS_NOINLINE ThrP::Workspace<Words> &ThrP::getWorkspace() {
    static thread_local Workspace<Words> workspace;
    return workspace;
}

ThrPMove ThrP::safeEff(const Position::State &state, const Position::Pool &positions, const Position::ProbabilityResult &probability,
                       const DynamicBitset &flags) {
    const JavaSafeEff::Move move = JavaSafeEff().analyze(state, positions, probability, flags);
    if (move.kind == JavaSafeEff::Move::Kind::None) return {};
    return {move.kind == JavaSafeEff::Move::Kind::Open ? ThrPMove::Kind::Open : ThrPMove::Kind::Chord, move.cell, move.flags};
}

ThrP::Result ThrP::analyzeUnsupported(Position::State &state, Position::Pool &positions, const DynamicBitset &flags, Fallback fallback) {
    if (fallback == Fallback::None)
        return {Status::UnsupportedBoard, Reason::None, Engine::None, {}, Position().countWays(state, positions), 0, 0, 0, {}};
    const Position::ProbabilityResult probability = Position().analyzeProbability(state, positions);
    const ThrPMove move = safeEff(state, positions, probability, flags);
    const Engine engine = move.kind == ThrPMove::Kind::None ? Engine::None : Engine::JavaSafeEff;
    return {Status::UnsupportedBoard, Reason::None, engine, move, probability.totalWays, 0, 0, 0, {}};
}

ThrP::Result ThrP::analyze(Position::State &state, Position::Pool &positions, const DynamicBitset &flags, int spent,
                         const Config &config, ThrPObserver<Progress> progress) {
    const int cells = state.board.cells.rows() * state.board.cells.cols();
    if (cells <= 128) return analyzeSized<2>(state, positions, flags, spent, config, progress);
    if (cells <= 256) return analyzeSized<4>(state, positions, flags, spent, config, progress);
    return analyzeSized<8>(state, positions, flags, spent, config, progress);
}

template <int Words>
ThrP::Result ThrP::analyzeSized(Position::State &state, Position::Pool &positions, const DynamicBitset &flags, int spent,
                              const Config &config, ThrPObserver<Progress> progress) {
    Workspace<Words> &workspace = getWorkspace<Words>();
    const ObservedBoard::Result &board = state.board;
    const int cols = board.cells.cols();
    const ThrPBoard dimensions(board.cells.rows(), cols, board.totalMines, workspace.neighbors);
    const ThrPGeometry<Words> geometry(dimensions, workspace.adjacent);
    const int cells = dimensions.cells;
    const bool checkProof = spent < 100 * (cells - dimensions.mines) / config.filter.minThrPPercent;
    ThrPView<Words> view{};
    flags.forEachSetBit([&](int cell) { view.flags.set(cell); });
    // 危险：证优只读取已揭格的数字。
    std::uint8_t digits[Words * 64];
    for (int cell = 0; cell < cells; ++cell) {
        const int row = cell / cols, col = cell % cols;
        if (ObservedBoard().isNumber(board.cells[row][col])) {
            view.revealed.set(cell);
            digits[cell] = ObservedBoard().numberValue(board.cells[row][col]);
        }
    }
    ThrPMove proven;
    long double legal;
    if (checkProof) {
        const Position::ProbabilityResult probability = Position().analyzeProbability(state, positions);
        legal = probability.totalWays;
        typename ThrPMoveProof<Words>::Facts facts{{}, {}, ThrPCells<Words>(cells)};
        const ThrPCells<Words> hidden = ThrPCells<Words>(cells) & ~view.revealed;
        hidden.forEachSetBit([&](int cell) {
            const long double mine = Probability().mineProbability(probability.boxes, positions.probabilities, cell, board, state.basic, state.structure);
            if (mine == 1.0L) facts.mines.set(cell);
            else if (mine == 0.0L) facts.safe.set(cell);
        });
        proven = ThrPMoveProof<Words>().prove(geometry, view, digits, facts);
    } else legal = Position().countWays(state, positions);
    Result result{Status::Exact, Reason::None, Engine::None, proven, legal, 0, 0, 0, {}};
    auto fallback = [&]() {
        if (config.fallback != Fallback::JavaSafeEff) return;
        const Position::ProbabilityResult probability = Position().analyzeProbability(state, positions);
        result.move = safeEff(state, positions, probability, flags);
        if (result.move.kind != ThrPMove::Kind::None) result.engine = Engine::JavaSafeEff;
    };
    if (result.move.kind != ThrPMove::Kind::None) {
        result.reason = Reason::Proved;
        result.engine = Engine::MoveProof;
        if (config.moveOnlyIfProved) {
            result.status = Status::ProofOnly;
            return result;
        }
    }
    if (legal > config.filter.maxLayouts) {
        result.status = Status::TooManyLayouts;
        if (result.move.kind == ThrPMove::Kind::None) fallback();
        return result;
    }

    ThrPFilterProgress scanned{};
    progress({Progress::Phase::Enumeration, legal, scanned, 0});
    auto reportFilter = [&](const ThrPFilterProgress &filtering) {
        scanned = filtering;
        progress({Progress::Phase::Filtering, legal, filtering, 0});
    };

    typename ThrPLayoutFilter<Words>::Result &filtered = workspace.filtered;
    ThrPLayoutFilter<Words>().select(geometry, board, state.basic, view, spent, config.filter.minThrPPercent, config.filter.jointMemory, filtered, reportFilter);
    result.eligible = filtered.layouts.size;
    result.rootDomCalls = filtered.domCalls;
    result.rootNodes = filtered.nodes;
    auto reportSearch = [&](std::size_t queries) { progress({Progress::Phase::Search, legal, scanned, queries}); };
    result.move = ThrPStrategy<Words>().solve(geometry, filtered.layouts, view, spent, result.move, config.filter.minThrPPercent, config.useCeff,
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
