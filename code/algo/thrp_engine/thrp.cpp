#include "algo/thrp_engine/thrp.h"

#include "algo/thrp_engine/basic/java_safeeff.h"
#include "algo/thrp_engine/move_proof/move_proof.h"

namespace mss {

void ThrP::offerFallback(const thrp::Move &move, Result &result) {
    if (move.kind == thrp::Move::Kind::None) return;
    vector<thrp::Strategy::Result::Evaluation> &evaluations = result.strategy.evaluations;
    if (evaluations.size) evaluations[0].move = move;
    else evaluations.push_back({move});
    result.engine = Result::Engine::JavaSafeEff;
}

template <int Words>
ThrP::Result ThrP::analyzeSized(Position::State &state, Position::Pool &positions, const DynamicBitset &flags, int spent,
                              const vector<int> &requested, const Config &config, const std::function<void(const Progress &)> &progress) {
    const probability::ObservedBoard::Result &board = state.board;
    const thrp::Board::Geometry<Words> geometry(board.cells.rows(), board.cells.cols(), board.totalMines);
    const thrp::Board &dimensions = geometry.board;
    const int cells = dimensions.cells;
    const int minThrPPercent = config.strategy.scoring.minThrPPercent;
    const bool checkProof = !requested.size && spent < 100 * (cells - dimensions.mines) / minThrPPercent;
    thrp::BoardState<Words> boardState{};
    flags.forEachSetBit([&](int cell) { boardState.flags.set(cell); });
    // 危险：证优只读取已揭格的数字。
    std::uint8_t digits[Words * 64];
    for (int cell = 0; cell < cells; ++cell) {
        const probability::ObservedBoard::CellState value = board.cells[0][cell];
        if (probability::ObservedBoard().isNumber(value)) {
            boardState.revealed.set(cell);
            if (checkProof) digits[cell] = probability::ObservedBoard().numberValue(value);
        }
    }
    thrp::Move proven;
    long double legal;
    if (checkProof) {
        const Position::ProbabilityResult probability = Position().analyzeProbability(state, positions);
        legal = probability.totalWays;
        thrp::MoveProof::Facts<Words> facts{{}, {}, thrp::Cells<Words>(cells)};
        const thrp::Cells<Words> hidden = thrp::Cells<Words>(cells) & ~boardState.revealed;
        hidden.forEachSetBit([&](int cell) {
            const long double mine = probability::Probability().mineProbability(probability.boxes, positions.probabilities, cell, board, state.basic, state.structure);
            if (mine == 1.0L) facts.mines.set(cell);
            else if (mine == 0.0L) facts.safe.set(cell);
        });
        proven = thrp::MoveProof().prove(geometry, boardState, {digits, cells}, facts);
    } else legal = Position().countWays(state, positions);
    using Completion = Result::Completion;
    const bool proved = proven.kind != thrp::Move::Kind::None;
    Completion completion = Completion::Exact;
    if (proved && config.moveOnlyIfProved) completion = Completion::ProofOnly;
    else if (legal > config.maxLayouts) completion = Completion::TooManyLayouts;
    const bool search = completion == Completion::Exact;

    std::function<void(const thrp::Strategy::Progress &)> notify;
    if (search && progress) {
        progress({Progress::Phase::Enumeration, legal, {}, 0});
        notify = [&](const thrp::Strategy::Progress &value) {
            const Progress::Phase phase = value.phase == thrp::Strategy::Progress::Phase::Filtering ?
                Progress::Phase::Filtering : Progress::Phase::Search;
            progress({phase, legal, value.filtered, value.queries});
        };
    }
    Result result{completion, proved ? Result::Reason::Proved : Result::Reason::None,
        proved ? Result::Engine::MoveProof : Result::Engine::None, legal,
        search ? thrp::Strategy().solve(state, geometry, boardState, spent, proven, requested, config.strategy, notify) : thrp::Strategy::Result{}};
    if (search) {
        if (result.strategy.exhausted) result.completion = Completion::QueryLimit;
        if (!proved && result.move().kind != thrp::Move::Kind::None) {
            result.engine = Result::Engine::BruteForce;
            if (!result.strategy.exhausted)
                result.reason = result.strategy.evaluations[0].reachedUpperBound ? Result::Reason::Proved : Result::Reason::Searched;
        }
    } else if (proved) result.strategy.evaluations.push_back({proven});
    if (result.completion != Result::Completion::Exact && result.move().kind == thrp::Move::Kind::None &&
        !requested.size && config.fallback == Config::Fallback::JavaSafeEff) {
        const Position::ProbabilityResult probability = Position().analyzeProbability(state, positions);
        offerFallback(JavaSafeEff().analyze(state, positions, probability, flags), result);
    }
    return result;
}

ThrP::Result ThrP::analyze(Position::State &state, Position::Pool &positions, const DynamicBitset &flags, int spent,
        const vector<int> &requested, const Config &config, const std::function<void(const Progress &)> &progress) {
    const int cells = state.board.cells.rows() * state.board.cells.cols();
    if (cells <= 128) return analyzeSized<2>(state, positions, flags, spent, requested, config, progress);
    if (cells <= 256) return analyzeSized<4>(state, positions, flags, spent, requested, config, progress);
    if (cells <= thrp::Board::maxCells) return analyzeSized<8>(state, positions, flags, spent, requested, config, progress);

    Result result{Result::Completion::UnsupportedBoard, Result::Reason::None, Result::Engine::None, 0, {}};
    if (requested.size || config.fallback == Config::Fallback::None) result.legal = Position().countWays(state, positions);
    else {
        const Position::ProbabilityResult probability = Position().analyzeProbability(state, positions);
        result.legal = probability.totalWays;
        offerFallback(JavaSafeEff().analyze(state, positions, probability, flags), result);
    }
    return result;
}

} // 命名空间 mss
