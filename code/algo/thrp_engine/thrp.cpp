#include "algo/thrp_engine/thrp.h"

#include "core/assert.h"
#include "core/compiler.h"
#include "core/datastructure/dynamic_bitset.h"

namespace mss {

struct ThrP::Workspace {
    thrp::BruteForce::Result exact;
    thrp::Network::Decision decision;
    vector<float> scores;
    vector<int> empty, guesses;
    DynamicBitset targets;
};

MSS_NOINLINE ThrP::Workspace &ThrP::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

ThrP::Config::Fallback ThrP::Config::fallback() const {
    if (network.hasValue()) return Fallback::Network;
    if (javaSafeEff.hasValue()) return Fallback::JavaSafeEff;
    return Fallback::None;
}

bool ThrP::Result::recommendation(thrp::Move &move) const {
    if (engine == Engine::MoveProof)
        move = moveProof->move;
    else if (engine == Engine::BruteForce && bruteForce->recommended >= 0)
        move = bruteForce->moves[bruteForce->recommended].move;
    else if (engine == Engine::JavaSafeEff)
        move = javaSafeEff->move;
    else if (engine == Engine::WinRate)
        move = winRate;
    else if (engine == Engine::Network && network->recommended >= 0)
        move = network->moves[network->recommended].move;
    else
        return false;
    return true;
}

bool ThrP::recommend(Position::State &position, Position::Pool &positions, const Config &config, thrp::Move &move) {
    Workspace &workspace = getWorkspace();
    const vector<int> &empty = workspace.empty;
    thrp::Network::Decision &decision = workspace.decision;
    return dispatch(position, positions, config, nullptr, empty, nullptr, decision, &move, nullptr);
}

bool ThrP::recommend(Position::State &position, Position::Pool &positions, const Config &config, const thrp::Network::Model &model,
                     thrp::Move &move) {
    Workspace &workspace = getWorkspace();
    const vector<int> &empty = workspace.empty;
    thrp::Network::Decision &decision = workspace.decision;
    return dispatch(position, positions, config, &model, empty, nullptr, decision, &move, nullptr);
}

void ThrP::start(Position::State &position, Position::Pool &positions, const Config &config, const vector<int> &requested,
                 thrp::BruteForce::Pool &search, Result &result) {
    Workspace &workspace = getWorkspace();
    thrp::Network::Decision &decision = workspace.decision;
    dispatch(position, positions, config, nullptr, requested, &search, decision, nullptr, &result);
}

void ThrP::start(Position::State &position, Position::Pool &positions, const Config &config, const thrp::Network::Model &model,
                 const vector<int> &requested, thrp::BruteForce::Pool &search, Result &result) {
    Workspace &workspace = getWorkspace();
    thrp::Network::Decision &decision = workspace.decision;
    dispatch(position, positions, config, &model, requested, &search, decision, nullptr, &result);
}

bool ThrP::prepare(Position::State &position, Position::Pool &positions, const Config &config, thrp::Network::Decision &decision,
                   Result &result) {
    decision.moves.clear();
    decision.boardFeatures.clear();
    decision.candidateFeatures.resize(0, 0, 0.f);
    Workspace &workspace = getWorkspace();
    const vector<int> &empty = workspace.empty;
    return dispatch(position, positions, config, nullptr, empty, nullptr, decision, nullptr, &result);
}

// recommend 返回有无推荐，prepare 返回是否需要外部推理，start 通过 result 发布。
bool ThrP::dispatch(Position::State &position, Position::Pool &positions, const Config &config, const thrp::Network::Model *model,
                    const vector<int> &requested, thrp::BruteForce::Pool *search, thrp::Network::Decision &decision,
                    thrp::Move *move, Result *result) {
    using Engine = Result::Engine;
    using Fallback = Config::Fallback;
    using Proof = thrp::MoveProof;
    if (search) search->clear();
    if (result) *result = Result{};
    if (!position.remainingSafe()) return false;
    const Position::ProbabilityResult probability = Position().analyzeProbability(position, positions);
    if (!probability.totalWays) return false;

    auto publish = [&](const Proof::Result &proof) {
        if (move) {
            *move = proof.move;
            return true;
        }
        result->engine = Engine::MoveProof;
        result->moveProof = proof;
        return false;
    };
    if (!requested.size) {
        Proof::Result proof;
        if (Proof().analyze(position, probability, positions.probabilities, proof)) return publish(proof);
    }
    Workspace &workspace = getWorkspace();
    if (config.exact.hasValue()) {
        thrp::BruteForce::Result &exact = workspace.exact;
        const bool accepted = search ? thrp::BruteForce().start(position, positions, requested, *config.exact, *search, exact)
                                     : thrp::BruteForce().solve(position, positions, requested, *config.exact, exact);
        if (!Cancellation::Check().running()) return false;
        if (accepted) {
            // 零达标也是精确结论，不能交给后备策略。
            if (move) {
                if (exact.recommended < 0) return false;
                *move = exact.moves[exact.recommended].move;
                return true;
            }
            result->engine = Engine::BruteForce;
            thrp::BruteForce::Result &out = result->bruteForce.emplace();
            out.scoring = exact.scoring;
            out.minThrP = exact.minThrP;
            out.completion = exact.completion;
            out.totalLayouts = exact.totalLayouts;
            out.eligibleLayouts = exact.eligibleLayouts;
            out.queries = exact.queries;
            out.rootDomCalls = exact.rootDomCalls;
            out.recommended = exact.recommended;
            out.moves.swap(exact.moves);
            out.distributions.data.swap(exact.distributions.data);
            out.winsByExtraClicks.data.swap(exact.winsByExtraClicks.data);
            return false;
        }
    }
    const Fallback fallback = config.fallback();
    thrp::Network network;
    if (fallback == Fallback::None || (fallback == Fallback::Network &&
        !network.supports(position.board.cells.rows(), position.board.cells.cols(), position.board.totalMines))) {
        if (result) result->outOfRange = true;
        return false;
    }
    if (fallback == Fallback::JavaSafeEff && !requested.size) {
        thrp::JavaSafeEff::Result answer;
        if (!thrp::JavaSafeEff().analyze(position, positions, probability, *config.javaSafeEff, answer)) return false;
        if (move) {
            *move = answer.move;
            return true;
        }
        result->engine = Engine::JavaSafeEff;
        result->javaSafeEff = answer;
        return false;
    }
    if (fallback != Fallback::Network) return false;
    DynamicBitset &targets = workspace.targets;
    if (requested.size) {
        targets.resize(position.board.cells.rows() * position.board.cells.cols());
        targets.clear();
        for (int i = 0; i < requested.size; ++i) {
            const int cell = requested[i];
            assert_(cell >= 0 && cell < targets.size() && !targets.test(cell), "指定格须在盘内且互异");
            targets.set(cell);
        }
    }
    thrp::Move unique;
    const int surviving = network.prepare(position, positions, probability, *config.network, unique, decision);
    if (!surviving) {
        if (!decision.safeOnly()) return false;
        vector<int> &guesses = workspace.guesses;
        WinRate().recommend(position, positions, config.winRate, guesses);
        if (!guesses.size || (requested.size && !targets.test(guesses[0]))) return false;
        const thrp::Move guess(thrp::Move::Kind::Open, guesses[0], 0, 0);
        if (move) {
            *move = guess;
            return true;
        }
        result->engine = Engine::WinRate;
        result->winRate = guess;
        return false;
    }
    if (surviving == 1) {
        if (requested.size && !targets.test(unique.cell)) return false;
        return publish({Proof::Result::Kind::UniqueCandidate, unique});
    }
    if (!move && !search) return true;
    assert_(model && model->hasWeights(), "同步推理需要已加载的网络模型");
    vector<float> &scores = workspace.scores;
    const int count = decision.moves.size;
    const float lambda = network.infer(*model, decision, scores);
    if (Cancellation::Check().cancelled()) return false;
    if (move) {
        *move = network.finish(decision, {scores.data, count});
        return true;
    }
    finish(decision, {scores.data, count}, *result);
    result->network->lambda = lambda;
    if (requested.size) {
        thrp::Network::Result &out = *result->network;
        int kept = 0;
        for (int i = 0; i < count; ++i) {
            const thrp::Network::Result::Score &candidate = out.moves[i];
            if (!targets.test(candidate.move.cell)) continue;
            if (!kept || candidate.score > out.moves[out.recommended].score ||
                (candidate.score == out.moves[out.recommended].score && candidate.move < out.moves[out.recommended].move))
                out.recommended = kept;
            out.moves[kept++] = candidate;
        }
        out.moves.resize(kept);
        if (!kept) *result = Result{};
    }
    return false;
}

void ThrP::advance(unsigned long long queryBudget, thrp::BruteForce::Pool &search, Result &result) {
    if (result.engine == Result::Engine::BruteForce && search.searching())
        thrp::BruteForce().advance(queryBudget, search, *result.bruteForce);
}

void ThrP::finish(const thrp::Network::Decision &decision, span<const float> scores, Result &result) {
    result = Result{};
    result.engine = Result::Engine::Network;
    thrp::Network().finish(decision, scores, result.network.emplace());
}

} // namespace mss
