#pragma once

#include <cstdint>
#include "core/datastructure/span.h"

#include "algo/thrp_engine/board.h"
#include "algo/thrp_engine/move.h"
#include "core/datastructure/dynamic_bitset.h"
#include "game/position.h"

namespace mss::nn_trainer {

struct Sample;

struct Teacher {
    enum class Layer { MoveProof, MicroThrP, NN };
    enum class Check { Exact, Deferred };
    struct Decision {
        Layer layer;
        mss::thrp::Move move;
    };
    struct Timing {
        long long proofNs; // 首招证优的累计纳秒数，含孤岛证优。
        int proofCalls;

        Timing() : proofNs(0), proofCalls(0) {}
    };

    // 按 v2 特征约定连续传给 GPU。alive 与候选索引同序，表示存在相容的存活摆法。
    struct NetworkInput {
        struct Features {
            unsigned char revealMask, clicks, revealCount, certainSafe, javaSafeEff, reserved[3];
            float openSurvival, addedMineSum, addedMineMin, revealedMineSum, revealedMineMax;
        };

        unsigned char view[256], frontier[256], safe[256], mine[256];
        std::uint16_t remaining, unknownMines, flags;
        double probability[256];
        float logSurvival[256];
        mss::vector<mss::thrp::Move> actions;
        mss::vector<Features> features;
        mss::vector<unsigned char> alive;
        // 待检位沿用双击邻域顺序。单开使用第 0 位，根节点全部校验后为零。
        mss::vector<unsigned char> pending;
        int java;

    };

    Teacher();
    // 优先证优，再试小残局求解。只有返回 NN 时覆写 output 并请求 GPU 选招。
    Decision choose(mss::Position::State &position, mss::Position::Pool &positions, const mss::DynamicBitset &flags,
                    int clicks, NetworkInput &output, Timing &timing, Check check = Check::Exact, bool enableMicroThrP = true);
    int select(mss::Position::State &position, mss::Position::Pool &positions, NetworkInput &input,
               mss::span<const float> logits, double tau);

    // 补齐已保留根局面的 24 通道和 14 标量训练块。发生在根准备阶段，不参与模型输入。
    void writeExtra(Sample &sample, Position::State &position, Position::Pool &pool, const DynamicBitset &flags);

  private:
    const mss::thrp::Board board;
    mss::vector<mss::probability::ObservedBoard::Delta::Change> assumptions;
    bool validate(mss::Position::State &position, mss::Position::Pool &positions, NetworkInput &input, int index);
    void network(mss::Position::State &position, mss::Position::Pool &positions, const mss::DynamicBitset &flags,
                 const mss::Position::ProbabilityResult &probability, NetworkInput &output, Check check);
};

}


