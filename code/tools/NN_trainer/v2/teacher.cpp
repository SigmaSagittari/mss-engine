#include "teacher.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>

#include "algo/thrp_engine/basic/java_safeeff.h"
#include "algo/thrp_engine/bruteforce/strategy.h"
#include "algo/thrp_engine/move_proof/move_proof.h"
#include "algo/winrate_engine/winrate.h"
#include "tools/NN_trainer/common/shards.h"

namespace mss::nn_trainer {

using Move = mss::thrp::Move;
using Board = mss::probability::ObservedBoard;
using Mark = mss::probability::Basic::Mark;
using Position = mss::Position;
using Clock = std::chrono::steady_clock;

Teacher::Teacher() : board(16, 16, 40) {}

bool Teacher::validate(Position::State &position, Position::Pool &positions, NetworkInput &input, int index) {
    if (input.pending[index] == 0 || !input.alive[index]) return input.alive[index];
    input.alive[index] = GameRunner().survives(position, positions, input.actions[index], input.pending[index], board, assumptions);
    input.pending[index] = 0;
    return input.alive[index];
}

int Teacher::select(Position::State &position, Position::Pool &positions, NetworkInput &input,
                    span<const float> logits, double tau) {
    mss::assert_(logits.size == (int)input.actions.size, "模型输出招法数不符");
    for (;;) {
        int best = -1;
        for (int i = 0; i < (int)logits.size; ++i) {
            mss::assert_(std::isfinite(logits[i]), "模型输出非有限值");
            if (input.alive[i] && (best < 0 || logits[i] > logits[best])) best = i;
        }
        mss::assert_(best >= 0, "模型没有存活候选");
        if (!validate(position, positions, input, best)) continue;
        const int java = input.java;
        if (java < 0 || tau <= 0 || (double)logits[best] - logits[java] > tau) return best;
        mss::assert_(validate(position, positions, input, java), "JavaSafeEff 招法须存活");
        return java;
    }
}

Teacher::Decision Teacher::choose(Position::State &position, Position::Pool &positions, const mss::DynamicBitset &flags,
        int clicks, NetworkInput &output, Timing &timing, Check check, bool enableMicroThrP) {
    const Position::ProbabilityResult probability = Position().analyzeProbability(position, positions);
    const Clock::time_point start = Clock::now();
    const Move proven = mss::thrp::MoveProof().prove(position, positions, probability, flags);
    timing.proofNs += std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
    ++timing.proofCalls;
    if (proven.kind != Move::Kind::None) return {Layer::MoveProof, proven};

    if (enableMicroThrP && position.remainingSafe() <= 20 && probability.totalWays <= 8) {
        const mss::thrp::Strategy::Config config{{100, 0}, mss::thrp::Scoring::Config::Mode::Exponential, 500};
        const mss::thrp::Strategy::Result result = mss::thrp::Strategy().solve(position, flags, clicks, config);
        const Move move = result.move();
        if (move.kind != Move::Kind::None) return {Layer::MicroThrP, move};
    }

    network(position, positions, flags, probability, output, check);
    return {Layer::NN, Move{}};
}

void Teacher::network(Position::State &position, Position::Pool &positions, const mss::DynamicBitset &flags,
        const Position::ProbabilityResult &probability, NetworkInput &output, Check check) {
    const Move java = mss::JavaSafeEff().analyze(position, positions, probability, flags);
    const Board::Result &observed = position.board;
    const mss::vector<mss::thrp::Board::Neighbors> &neighbors = board.neighbors();
    auto revealed = [&](int cell) { return Board().isNumber(observed.cells[0][cell]); };
    mss::probability::Probability solver;
    output.remaining = position.remainingSafe();
    output.unknownMines = board.mines;
    output.flags = 0;
    for (int cell = 0; cell < board.cells; ++cell) {
        const bool flagged = flags.test(cell);
        const bool shown = revealed(cell);
        const int digit = (int)observed.cells[0][cell];
        const long double risk = shown ? 0.0L : solver.mineProbability(probability.boxes, positions.probabilities, cell,
            observed, position.basic, position.structure);
        output.view[cell] = flagged ? 10 : digit;
        output.flags += flagged;
        bool frontier = false;
        if (output.view[cell] >= 9) {
            const mss::thrp::Board::Neighbors &near = neighbors[cell];
            for (int j = 0; j < near.count && !frontier; ++j) frontier = revealed(near.cells[j]);
        }
        output.frontier[cell] = frontier;
        output.safe[cell] = risk == 0;
        output.mine[cell] = risk == 1;
        output.unknownMines -= output.mine[cell];
        output.probability[cell] = risk;
        output.logSurvival[cell] = std::log(std::max(1e-12L, 1 - risk));
    }

    GameRunner().candidates(observed, flags, board, output.actions);
    GameRunner().include(java, output.actions);
    const int count = output.actions.size;
    output.features.resize(count);
    output.alive.resize(count);
    output.pending.resize(count);
    output.java = -1;
    int surviving = 0;
    for (int i = 0; i < count; ++i) {
        const Move &move = output.actions[i];
        const bool chord = move.kind == Move::Kind::Chord;
        const int cell = move.cell;
        NetworkInput::Features arm{};
        arm.javaSafeEff = move == java;
        if (arm.javaSafeEff) output.java = i;
        arm.clicks = move.clicks();
        bool alive = true;
        unsigned char pending = 0;
        if (!chord) {
            arm.revealCount = 1;
            arm.openSurvival = 1 - output.probability[cell];
            arm.certainSafe = output.safe[cell];
            if (output.mine[cell]) {
                // 定死的雷直接排除，边缘数值上的 1 仍用逻辑摆法数确认。
                if (position.basic.marks[0][cell] == Mark::F) alive = false;
                else pending = 1;
            }
        } else {
            arm.certainSafe = 1;
            arm.addedMineMin = move.addFlags ? 1.f : 0.f;
            const mss::thrp::Board::Neighbors &near = neighbors[cell];
            for (int j = 0; j < near.count; ++j) {
                const int target = near.cells[j], bit = 1 << j;
                const float p = (float)output.probability[target];
                if (move.addFlags & bit) {
                    arm.addedMineSum += p;
                    arm.addedMineMin = std::min(arm.addedMineMin, p);
                } else if (output.view[target] == 9) {
                    arm.revealMask |= bit;
                    ++arm.revealCount;
                    arm.revealedMineSum += p;
                    arm.revealedMineMax = std::max(arm.revealedMineMax, p);
                    arm.certainSafe &= output.safe[target];
                }
                if (!(move.addFlags & bit) && !flags.test(target)) continue;
                // 相邻旗数与数字相同，存活等价于这组旗都是真雷。
                if (output.safe[target]) alive = false;
                else if (!output.mine[target]) pending |= bit;
            }
        }
        output.alive[i] = alive;
        output.pending[i] = alive ? pending : 0;
        if (check == Check::Exact && alive) alive = validate(position, positions, output, i);
        mss::assert_(!arm.javaSafeEff || alive, "JavaSafeEff 招法须存活");
        output.features[i] = arm;
        surviving += alive;
    }
    mss::assert_(surviving > 0, "需要模型决策时没有存活候选");
}

void Teacher::writeExtra(Sample &sample, Position::State &position, Position::Pool &pool, const DynamicBitset &flags) {
    require(sample.extra.size() == (24 * cells + 14 * sample.arms.size()) * sizeof(float), "v2 训练特征块长度与候选数不符");
    using Bits = bitMask<4>;
    const int paid = sample.paid;
    float planes[4 * cells];
    unsigned char *const payload = sample.extra.data();
    const int scalars = 24 * cells * sizeof(float);
    const Position::ProbabilityResult p = Position().analyzeProbability(position, pool);
    const vector<thrp::Board::Neighbors> &neighbors = board.neighbors();
    Bits provenMines, hidden;
    bool certainSafe = false;
    long double risk[cells];
    float *zero = planes;
    float *minDigit = planes + cells;
    std::fill_n(zero, 2 * cells, 0.f);
    for (int i = 0; i < cells; ++i) {
        risk[i] = mss::probability::Probability().mineProbability(p.boxes, pool.probabilities, i,
                                                                 position.board, position.basic, position.structure);
        if (Board().isNumber(position.board.cells[0][i])) continue;
        hidden.set(i);
        if (risk[i] == 1) provenMines.set(i);
        else if (risk[i] == 0 && !flags.test(i)) certainSafe = true;
    }
    (hidden & ~provenMines).forEachSetBit([&](int i) {
        if (flags.test(i)) return;
        mss::probability::Observe::Result observation;
        Position().observe(position, p, pool.probabilities, i, observation);
        zero[i] = observation.probability[0];
        const mss::thrp::Board::Neighbors &near = neighbors[i];
        int known = 0;
        for (int j = 0; j < near.count; ++j) known += provenMines.test(near.cells[j]);
        minDigit[i] = observation.probability[known];
    });
    const float slope = 20 * std::log(2.0) * 1.36 / std::clamp(paid + .34 * position.remainingSafe(), 45., 105.);
    for (int i = 0; i < cells; ++i) {
        float maxZero = 0;
        const mss::thrp::Board::Neighbors &near = neighbors[i];
        for (int j = 0; j < near.count; ++j) maxZero = std::max(maxZero, zero[near.cells[j]]);
        planes[2 * cells + i] = (1 - zero[i]) * (1 - .87f * maxZero);
        planes[3 * cells + i] = slope;
    }

    std::memcpy(payload + 20 * cells * sizeof(float), planes, sizeof(planes));

    mss::vector<int> requested;
    for (int i = 0; i < (int)sample.arms.size(); ++i) {
        const Move &move = sample.arms[i].move;
        const int cell = move.cell;
        float extra[4]{};
        unsigned char *const target = payload + scalars + (14 * i + 10) * sizeof(float);
        if (move.kind == Move::Kind::Open) {
            extra[0] = 1 - risk[cell];
            if (!certainSafe && risk[cell] < 1) requested.push_back(cell);
            std::memcpy(target, extra, sizeof(extra));
            continue;
        }
        assumptions.resize(0);
        Bits newFlags, nearFlags;
        bool impossible = false;
        const mss::thrp::Board::Neighbors &near = neighbors[cell];
        for (int j = 0; j < near.count; ++j) {
            const int target = near.cells[j];
            const bool add = (move.addFlags & (1 << j)) != 0;
            if (add) {
                newFlags.set(target);
                const mss::thrp::Board::Neighbors &aroundFlag = neighbors[target];
                for (int k = 0; k < aroundFlag.count; ++k) nearFlags.set(aroundFlag.cells[k]);
            }
            if (!add && !flags.test(target)) continue;
            if (risk[target] == 0) impossible = true;
            else if (risk[target] != 1) assumptions.push_back({target, position.board.cells[0][target], Board::CellState::ForcedMine});
        }
        extra[0] = impossible ? 0 : assumptions.size ? std::clamp(Position().countWays(position, assumptions, pool) / p.totalWays, 0.L, 1.L) : 1;
        extra[1] = (nearFlags & hidden & ~(provenMines | newFlags)).popcount();
        std::memcpy(target, extra, sizeof(extra));
    }
    if (!requested.size) return;
    Position::Pool referencePool;
    Position::State reference = Position().analyze(position.board, referencePool, GameRunner().positionConfig());
    mss::WinRate::Config config;
    using Config = mss::winrate::AnytimeSearch::Config;
    config.anytime = Config{6, 3, 1, 2, Config::Risk{2, 1}, 1024LL};
    mss::WinRate::Pool search;
    mss::WinRate::Result result;
    mss::WinRate().start(reference, referencePool, config, requested, search, result);
    if (result.completion == mss::WinRate::Result::Completion::Searching)
        mss::WinRate().advance(reference, referencePool, 1024, search, result);
    if (!result.moves.size) return;
    const int first = result.recommendedCount ? result.moves[result.recommendedFirst].cell : -1;
    std::sort(result.moves.data, result.moves.data + result.moves.size,
              [](const mss::WinRate::Result::Move &a, const mss::WinRate::Result::Move &b) {
                  return a.value != b.value ? a.value > b.value : a.cell < b.cell;
              });
    float rank[cells]{};
    for (int i = 0; i < (int)result.moves.size; ++i) rank[result.moves[i].cell] = 1.f - (float)i / (int)result.moves.size;
    for (int i = 0; i < (int)sample.arms.size(); ++i) {
        const Move &move = sample.arms[i].move;
        if (move.kind != Move::Kind::Open) continue;
        const float rankFeatures[]{float(move.cell == first), rank[move.cell]};
        std::memcpy(payload + scalars + (14 * i + 12) * sizeof(float), rankFeatures, sizeof(rankFeatures));
    }
}

} // 命名空间 mss::nn_trainer
