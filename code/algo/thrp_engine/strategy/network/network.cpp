#include "algo/thrp_engine/strategy/network/network.h"

#include <cmath>

#include "core/assert.h"
#include "core/compiler.h"

namespace mss::thrp {

struct Network::Workspace {
    Decision decision;
    NetworkType::Prediction prediction;
};

enum class Network::Board { Intermediate, Expert, Custom };

Network::Board Network::board(int rows, int cols, int mines) const {
    if (rows == 16 && cols == 16 && mines == 40) return Board::Intermediate;
    if (rows == 16 && cols == 30 && mines == 99) return Board::Expert;
    return Board::Custom;
}

MSS_NOINLINE Network::Workspace &Network::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

bool Network::supports(int rows, int cols, int mines) const {
    return rows > 0 && rows <= 100 && cols > 0 && cols <= 100 && mines >= 0 && mines < rows * cols &&
           !(rows == 9 && cols == 9 && mines == 10);
}

bool Network::Decision::ready() const { return prepared.status == NetworkPrepare::Result::Status::Ready; }

bool Network::Result::Score::betterThan(const Score &other) const {
    return score > other.score || (score == other.score && move < other.move);
}

void Network::Decision::clear() {
    prepared.clear();
    lambda = 0;
}

void Network::prepare(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                      const Config &config, Decision &decision) {
    const Board kind = board(position.board.cells.rows(), position.board.cells.cols(), position.board.totalMines);
    // 高级每多一击保留 82% 的分数，自定义盘固定取校准下限。
    decision.lambda = kind == Board::Intermediate ? config.manualLambda : kind == Board::Expert ? (float)-std::log(0.82) : 0.15f;
    NetworkPrepare().prepare(position, positions, probability, kind == Board::Custom, decision.prepared);
}

void Network::solve(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                    const Config &config, const NetworkType::Model &model, Detail detail, Result &result) {
    Workspace &workspace = getWorkspace();
    Decision &decision = workspace.decision;
    NetworkType::Prediction &prediction = workspace.prediction;
    prepare(position, positions, probability, config, decision);
    if (decision.ready()) NetworkCpu().infer(model, decision.prepared.input, decision.lambda, prediction);
    finish(decision, decision.ready() ? &prediction : nullptr, detail, result);
}

void Network::finish(const Decision &decision, const NetworkType::Prediction *prediction, Detail detail, Result &result) {
    using Status = NetworkPrepare::Result::Status;
    const Status status = decision.prepared.status;
    const NetworkType::Input &input = decision.prepared.input;
    const vector<NetworkType::Candidate> &moves = input.moves;
    result.moves.clear();
    result.recommended = -1;
    result.lambda = 0;
    auto move = [&](int index) {
        const NetworkType::Candidate &c = moves[index];
        return zini::Move(c.opened ? zini::Move::Kind::Chord : zini::Move::Kind::Open, c.cell, c.addFlags, c.removeFlags);
    };
    if (status != Status::Ready) {
        if (status == Status::Unique) {
            result.status = Result::Status::Unique;
            result.unique = move(0);
        } else if (status == Status::Cancelled) result.status = Result::Status::Cancelled;
        else {
            const bool safeOnly = board(input.rows, input.cols, input.mines) == Board::Custom;
            result.status = safeOnly ? Result::Status::UseWinRate : Result::Status::Empty;
        }
        return;
    }
    assert_(prediction, "网络候选需要评分");
    if (prediction->cancelled) {
        result.status = Result::Status::Cancelled;
        return;
    }
    const vector<float> &scores = prediction->scores;
    assert_(scores.size == moves.size, "评分与候选数量不符");
    result.status = Result::Status::Scored;
    result.lambda = prediction->lambda;
    result.recommended = 0;
    result.moves.resize(detail == Detail::Best ? 1 : scores.size);
    for (int i = 0; i < scores.size; ++i) {
        const Result::Score candidate{move(i), scores[i], moves[i].safe};
        const bool best = !i || candidate.betterThan(result.moves[result.recommended]);
        if (detail == Detail::All) {
            result.moves[i] = candidate;
            if (best) result.recommended = i;
        } else if (best) result.moves[0] = candidate;
    }
}

} // 命名空间 mss::thrp
