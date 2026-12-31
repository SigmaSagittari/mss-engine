#include "algo/thrp_engine/thrp.h"

#include "algo/thrp_engine/strategy/network/network.h"
#include "core/assert.h"
#include "core/compiler.h"
#include "core/datastructure/dynamic_bitset.h"

namespace mss {

struct ThrP::Workspace {
    thrp::BruteForce::Result bruteForce;
    thrp::Network::Result network;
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

bool ThrP::Result::recommendation(zini::Move &move) const {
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

template <class RunNetwork>
zini::Move ThrP::analyze(Position::State &position, Position::Pool &positions, const Config &config, const vector<int> &requested,
                         thrp::BruteForce::Pool *search, Result *result, RunNetwork runNetwork) {
    using Engine = Result::Engine;
    using Fallback = Config::Fallback;
    if (result) *result = Result{};
    if (search) search->clear();
    if (!position.remainingSafe()) return {};
    const Position::ProbabilityResult probability = Position().analyzeProbability(position, positions);
    if (!probability.totalWays) return {};

    auto prove = [&](const thrp::MoveProof::Result &proof) {
        if (result) {
            result->moveProof = proof;
            result->engine = Engine::MoveProof;
        }
        return proof.move;
    };
    thrp::MoveProof::Result proof;
    if (!requested.size && thrp::MoveProof().analyze(position, probability, positions.probabilities, proof)) return prove(proof);

    Workspace &workspace = getWorkspace();
    if (config.exact.hasValue()) {
        thrp::BruteForce::Result &exact = workspace.bruteForce;
        const bool accepted = search ? thrp::BruteForce().start(position, positions, requested, *config.exact, *search, exact)
                                     : thrp::BruteForce().solve(position, positions, requested, *config.exact, exact);
        if (!Cancellation::Check().running()) return {};
        if (accepted) {
            if (result) {
                result->bruteForce = exact;
                result->engine = Engine::BruteForce;
            }
            // 零达标也是精确结论，不能交给后备策略。
            return exact.recommended < 0 ? zini::Move{} : exact.moves[exact.recommended].move;
        }
    }
    const Fallback fallback = config.fallback();
    if (fallback == Fallback::JavaSafeEff) {
        thrp::JavaSafeEff::Result answer;
        if (requested.size || !thrp::JavaSafeEff().analyze(position, positions, probability, *config.javaSafeEff, answer)) return {};
        if (result) {
            result->javaSafeEff = answer;
            result->engine = Engine::JavaSafeEff;
        }
        return answer.move;
    }
    const int rows = position.board.cells.rows(), cols = position.board.cells.cols();
    if (fallback == Fallback::None || !thrp::Network().supports(rows, cols, position.board.totalMines)) {
        if (result) result->outOfRange = true;
        return {};
    }

    DynamicBitset &targets = workspace.targets;
    if (requested.size) {
        targets.resize(rows * cols);
        targets.clear();
        for (int i = 0; i < requested.size; ++i) {
            const int cell = requested[i];
            assert_(cell >= 0 && cell < targets.size() && !targets.test(cell), "指定格须在盘内且互异");
            targets.set(cell);
        }
    }
    thrp::Network::Result &out = workspace.network;
    if (!runNetwork(probability, out)) return {};
    using Status = thrp::Network::Result::Status;
    if (out.status == Status::Unique) {
        if (requested.size && !targets.test(out.unique.cell)) return {};
        return prove({thrp::MoveProof::Result::Kind::UniqueCandidate, out.unique});
    }
    if (out.status == Status::UseWinRate) {
        vector<int> &guesses = workspace.guesses;
        WinRate().recommend(position, positions, config.network->winRate, guesses);
        if (!guesses.size || (requested.size && !targets.test(guesses[0]))) return {};
        const zini::Move move(zini::Move::Kind::Open, guesses[0], 0, 0);
        if (result) {
            result->winRate = move;
            result->engine = Engine::WinRate;
        }
        return move;
    }
    if (out.status != Status::Scored) return {};
    if (requested.size) {
        int kept = 0;
        for (int i = 0; i < out.moves.size; ++i) {
            const thrp::Network::Result::Score &candidate = out.moves[i];
            if (!targets.test(candidate.move.cell)) continue;
            if (!kept || candidate.betterThan(out.moves[out.recommended])) out.recommended = kept;
            out.moves[kept++] = candidate;
        }
        out.moves.resize(kept);
        if (!kept) {
            out = thrp::Network::Result{};
            return {};
        }
    }
    if (result) {
        result->network = out;
        result->engine = Engine::Network;
    }
    return out.moves[out.recommended].move;
}

bool ThrP::recommend(Position::State &position, Position::Pool &positions, const Config &config, zini::Move &move,
                     const thrp::NetworkType::Model *model) {
    Workspace &workspace = getWorkspace();
    const vector<int> &empty = workspace.empty;
    const zini::Move best = analyze(position, positions, config, empty, nullptr, nullptr,
        [&](const Position::ProbabilityResult &probability, thrp::Network::Result &out) {
            assert_(model, "同步推理需要已加载的网络模型");
            thrp::Network().solve(position, positions, probability, config.network->policy, *model, thrp::Network::Detail::Best, out);
            return true;
        });
    if (best.cell < 0) return false;
    move = best;
    return true;
}

void ThrP::start(Position::State &position, Position::Pool &positions, const Config &config, const thrp::NetworkType::Model *model,
                 const vector<int> &requested, thrp::BruteForce::Pool &search, Result &result) {
    analyze(position, positions, config, requested, &search, &result,
        [&](const Position::ProbabilityResult &probability, thrp::Network::Result &out) {
            assert_(model, "同步推理需要已加载的网络模型");
            thrp::Network().solve(position, positions, probability, config.network->policy, *model, thrp::Network::Detail::All, out);
            return true;
        });
}

void ThrP::advance(unsigned long long queryBudget, thrp::BruteForce::Pool &search, Result &result) {
    if (result.engine == Result::Engine::BruteForce && search.searching())
        thrp::BruteForce().advance(queryBudget, search, *result.bruteForce);
}

bool ThrP::prepare(Position::State &position, Position::Pool &positions, const Config &config, thrp::Network::Decision &decision,
                   Result &result) {
    decision.clear();
    Workspace &workspace = getWorkspace();
    const vector<int> &empty = workspace.empty;
    analyze(position, positions, config, empty, nullptr, &result,
        [&](const Position::ProbabilityResult &probability, thrp::Network::Result &out) {
            thrp::Network network;
            network.prepare(position, positions, probability, config.network->policy, decision);
            if (decision.ready()) return false;
            network.finish(decision, nullptr, thrp::Network::Detail::All, out);
            return true;
        });
    return decision.ready();
}

void ThrP::finish(const thrp::Network::Decision &decision, const thrp::NetworkType::Prediction &prediction, Result &result) {
    result = Result{};
    Workspace &workspace = getWorkspace();
    thrp::Network::Result &out = workspace.network;
    thrp::Network().finish(decision, &prediction, thrp::Network::Detail::All, out);
    if (out.status == thrp::Network::Result::Status::Scored) {
        result.network = out;
        result.engine = Result::Engine::Network;
    }
}

} // 命名空间 mss
