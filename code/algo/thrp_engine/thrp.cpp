#include "algo/thrp_engine/thrp.h"

#include "algo/thrp_engine/strategy/java_safeeff/java_safeeff.h"
#include "algo/thrp_engine/move_proof/move_proof.h"

namespace mss {

void ThrP::offerFallback(const thrp::Move &move, Result &result) {
    result.engine = Result::Engine::JavaSafeEff;
    if (move.kind == thrp::Move::Kind::None) return;
    vector<thrp::Strategy::Result::Evaluation> &evaluations = result.strategy.evaluations;
    if (evaluations.size) evaluations[0].move = move;
    else evaluations.push_back({move});
}

bool ThrP::supportsSize(int cells) {
    return cells <= thrp::Board::maxCells;
}

ThrP::Result ThrP::analyze(Position::State &state, Position::Pool &positions, const DynamicBitset &flags, int spent,
        const vector<int> &requested, const Config &config, const std::function<void(const Progress &)> &progress,
        const std::function<const thrp::Network::Weights *()> &loadNetwork) {
    const probability::ObservedBoard::Result &board = state.board;
    const int cells = board.cells.rows() * board.cells.cols();
    if (!supportsSize(cells)) {
        Result result{Result::Completion::UnsupportedBoard, Result::Reason::None, Result::Engine::None, 0, {}, {}};
        if (requested.size || config.fallback == Config::Fallback::None) result.legal = Position().countWays(state, positions);
        else {
            const Position::ProbabilityResult probability = Position().analyzeProbability(state, positions);
            result.legal = probability.totalWays;
            offerFallback(JavaSafeEff().analyze(state, positions, probability, flags), result);
        }
        return result;
    }
    const bool beginner = isBeginner(board.cells.rows(), board.cells.cols(), board.totalMines);
    const Config::Takeover &limits = beginner ? config.beginner : config.cus;
    const thrp::Strategy::Config strategyConfig{{limits.minThrPPercent, limits.rootMemoryMiB * 1024ULL * 1024},
        config.scoring, (unsigned long long)limits.domLimit};
    const long double legal = Position().countWays(state, positions);
    thrp::Move proven;
    const bool checkProof = beginner ? spent < 100 * (cells - board.totalMines) / limits.minThrPPercent : legal > limits.maxLayouts;
    if (!requested.size && checkProof) {
        const Position::ProbabilityResult probability = Position().analyzeProbability(state, positions);
        proven = thrp::MoveProof().prove(state, positions, probability, flags);
    }
    using Completion = Result::Completion;
    const bool proved = proven.kind != thrp::Move::Kind::None;
    Completion completion = Completion::Exact;
    if (proved && config.moveOnlyIfProved) completion = Completion::ProofOnly;
    else if (legal > limits.maxLayouts) completion = Completion::TooManyLayouts;
    const bool search = completion == Completion::Exact;

    std::function<void(const thrp::Strategy::Progress &)> notify;
    if (search && progress) {
        progress({Progress::Phase::Enumeration, legal, 0, 0, 0, 0, 0});
        notify = [&](const thrp::Strategy::Progress &value) {
            const Progress::Phase phase = value.phase == thrp::Strategy::Progress::Phase::Filtering ?
                Progress::Phase::Filtering : Progress::Phase::Search;
            progress({phase, legal, value.filtered.analyzed, value.filtered.eligible, value.filtered.domCalls,
                value.filtered.nodes, value.queries});
        };
    }
    auto solve = [&]() -> thrp::Strategy::Result {
        if (!search) return {};
        thrp::Strategy strategy;
        if (requested.size) return strategy.solve(state, flags, spent, requested, strategyConfig, notify);
        if (proved) return strategy.solve(state, flags, spent, proven, strategyConfig, notify);
        return strategy.solve(state, flags, spent, strategyConfig, notify);
    };
    Result result{completion, proved ? Result::Reason::Proved : Result::Reason::None,
        proved ? Result::Engine::MoveProof : Result::Engine::None, legal, solve(), {}};
    if (search) {
        if (result.strategy.exhausted) result.completion = Completion::QueryLimit;
        if (!proved && result.move().kind != thrp::Move::Kind::None) {
            result.engine = Result::Engine::BruteForce;
            if (!result.strategy.exhausted)
                result.reason = result.strategy.evaluations[0].reachedUpperBound ? Result::Reason::Proved : Result::Reason::Searched;
        }
    } else if (proved) result.strategy.evaluations.push_back({proven});
    const bool useNetwork = config.fallback == Config::Fallback::NN &&
        board.cells.rows() == 16 && board.cells.cols() == 16 && board.totalMines == 40;
    if (result.completion != Result::Completion::Exact && result.move().kind == thrp::Move::Kind::None &&
        (useNetwork || (!requested.size && config.fallback != Config::Fallback::None))) {
        const Position::ProbabilityResult probability = Position().analyzeProbability(state, positions);
        if (useNetwork) {
            result.engine = Result::Engine::NN;
            if (!thrp::Network().rank(state, positions, flags, spent, probability, requested, loadNetwork, result.networkMoves))
                result.engine = Result::Engine::WeightsUnavailable;
        } else offerFallback(JavaSafeEff().analyze(state, positions, probability, flags), result);
    }
    return result;
}

} // 命名空间 mss
