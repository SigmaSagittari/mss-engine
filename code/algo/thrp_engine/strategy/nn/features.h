#pragma once

#include "algo/thrp_engine/board.h"
#include "algo/thrp_engine/move.h"
#include "core/datastructure/dynamic_bitset.h"
#include "game/position.h"

namespace mss::thrp {

// 中级 W64 策略的盘面、候选输入和相容性检验。格号和旗掩码与 Board 一致。
struct NetworkFeatures {
    struct Input {
        struct Features {
            float scalars[9];
            unsigned char revealMask;
        };
        // 危险：由 build 写满后读取，以便连续决策复用存储。
        float planes[20][16][16];
        vector<Features> features;
        vector<unsigned char> alive; // 完整校验时与候选同序，否则为空。
    };

    struct State {
        vector<unsigned char> alive, pending; // 与当前候选同序，pending 是仍需验证的格位。
    };

    int build(Position::State &position, Position::Pool &positions, const DynamicBitset &flags, int paid,
              const Position::ProbabilityResult &probability, bool exact, vector<Move> &moves, Input &input, State &state);
    bool validate(Position::State &position, Position::Pool &positions, const Move &move, int index, const Board &board, State &state);

  private:
    void chords(int cell, unsigned int available, int missing, unsigned int flags, vector<Move> &moves);
    void candidates(const probability::ObservedBoard::Result &board, const DynamicBitset &flags, const Board &dimensions, vector<Move> &moves);
    struct Workspace;
    Workspace &getWorkspace();
};

} // 命名空间 mss::thrp
