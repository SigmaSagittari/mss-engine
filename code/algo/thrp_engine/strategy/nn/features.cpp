#include "algo/thrp_engine/strategy/nn/features.h"
#include "algo/thrp_engine/move_proof/move_proof.h"
#include "core/compiler.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

namespace mss::thrp {

using ObservedBoard = probability::ObservedBoard;

struct NetworkFeatures::Workspace {
    vector<ObservedBoard::Delta::Change> assumptions;
};

MSS_NOINLINE NetworkFeatures::Workspace &NetworkFeatures::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

void NetworkFeatures::chords(int cell, unsigned int available, int missing, unsigned int flags, vector<Move> &moves) {
    if (!missing) {
        moves.push_back({Move::Kind::Chord, cell, (unsigned char)flags});
        return;
    }
    const unsigned int high = std::bit_floor(available);
    const unsigned int lower = available ^ high;
    if (std::popcount(lower) >= missing) chords(cell, lower, missing, flags, moves);
    chords(cell, lower, missing - 1, flags | high, moves);
}

void NetworkFeatures::candidates(const ObservedBoard::Result &board, const DynamicBitset &flags, const thrp::Board &dimensions, vector<Move> &moves) {
    const vector<thrp::Board::Neighbors> &neighbors = dimensions.neighbors();
    unsigned int reachable[16]{};
    for (int cell = 0; cell < 256; ++cell) {
        const int digit = (int)board.cells[0][cell];
        if (digit >= 1 && digit <= 8) reachable[cell / 16] |= 1u << (cell % 16);
    }
    for (int step = 0; step < 3; ++step) {
        unsigned int above = 0;
        for (int row = 0; row < 16; ++row) {
            const unsigned int here = reachable[row], below = row < 15 ? reachable[row + 1] : 0;
            reachable[row] = (here | (here << 1) | (here >> 1) | above | below) & 0xffffu;
            above = here;
        }
    }
    reachable[0] |= 0x8001u;
    reachable[15] |= 0x8001u;
    moves.resize(0);
    for (int cell = 0; cell < 256; ++cell) {
        if (flags.test(cell)) continue;
        const ObservedBoard::CellState value = board.cells[0][cell];
        if (!ObservedBoard().isNumber(value)) {
            if (reachable[cell / 16] & (1u << (cell % 16))) moves.push_back({Move::Kind::Open, cell});
            continue;
        }
        int missing = ObservedBoard().numberValue(value);
        if (!missing) continue;
        unsigned int available = 0;
        const thrp::Board::Neighbors &near = neighbors[cell];
        for (int i = 0; i < near.count; ++i) {
            const int at = near.cells[i];
            if (flags.test(at)) --missing;
            else if (!ObservedBoard().isNumber(board.cells[0][at])) available |= 1u << i;
        }
        const int reveals = std::popcount(available) - missing;
        if (missing >= 0 && reveals > 0 && !MoveProof().dominatedChord(missing, reveals))
            chords(cell, available, missing, 0, moves);
    }
}

bool NetworkFeatures::validate(Position::State &position, Position::Pool &positions, const Move &move, int index, const thrp::Board &board, State &state) {
    unsigned int mask = state.pending[index];
    if (!mask || !state.alive[index]) return state.alive[index];
    vector<ObservedBoard::Delta::Change> &assumptions = getWorkspace().assumptions;
    assumptions.resize(0);
    if (move.kind == Move::Kind::Chord) {
        const thrp::Board::Neighbors &near = board.neighbors()[move.cell];
        for (; mask; mask &= mask - 1) {
            const int cell = near.cells[std::countr_zero(mask)];
            assumptions.push_back({cell, position.board.cells[0][cell], ObservedBoard::CellState::ForcedMine});
        }
    } else assumptions.push_back({move.cell, position.board.cells[0][move.cell], ObservedBoard::CellState::ForcedSafe});
    state.alive[index] = Position().countWays(position, assumptions, positions) > 0;
    state.pending[index] = 0;
    return state.alive[index];
}

int NetworkFeatures::build(Position::State &position, Position::Pool &positions, const DynamicBitset &flags, int paid,
        const Position::ProbabilityResult &probability, bool exact, vector<Move> &moves, Input &input, State &state) {
    using Mark = probability::Basic::Mark;
    const ObservedBoard::Result &observed = position.board;
    const thrp::Board board(16, 16, 40);
    const vector<thrp::Board::Neighbors> &neighbors = board.neighbors();
    unsigned int revealed[18]{}, frontier[16];
    for (int cell = 0; cell < 256; ++cell)
        if (ObservedBoard().isNumber(observed.cells[0][cell])) revealed[cell / 16 + 1] |= 1u << (cell % 16);
    for (int row = 0; row < 16; ++row) {
        const unsigned int vertical = revealed[row] | revealed[row + 2];
        const unsigned int near = vertical | revealed[row + 1];
        frontier[row] = vertical | (near << 1) | (near >> 1);
    }

    constexpr long double minSurvival = 1e-12L;
    const float minLog = (float)std::log(minSurvival);
    const long double freeRisk = probability.boxes.tCellProbability;
    const long double freeSurvival = std::max(minSurvival, 1 - freeRisk);
    const float freeLog = freeSurvival == 1 ? 0.f : freeSurvival == minSurvival ? minLog : (float)std::log(freeSurvival);
    long double lastSurvival = 1;
    float lastLog = 0;
    double riskByCell[256];
    unsigned char view[256], safe[256], mines[256];
    int unknown = 40, flagged = 0;
    std::memset(input.planes, 0, 11 * sizeof input.planes[0]);
    probability::Probability solver;
    for (int cell = 0; cell < 256; ++cell) {
        const int row = cell / 16, col = cell % 16;
        const unsigned int bit = 1u << col;
        const bool hasFlag = flags.test(cell);
        const bool shown = revealed[row + 1] & bit;
        const Mark mark = position.basic.marks[0][cell];
        long double risk = 0;
        float logSurvival = 0;
        if (!shown && mark == Mark::T) {
            risk = freeRisk;
            logSurvival = freeLog;
        } else if (!shown && mark == Mark::F) {
            risk = 1;
            logSurvival = minLog;
        } else if (!shown && mark == Mark::H) {
            risk = solver.mineProbability(probability.boxes, positions.probabilities, cell, observed, position.basic, position.structure);
            const long double survival = std::max(minSurvival, 1 - risk);
            if (survival == minSurvival) logSurvival = minLog;
            else if (survival != 1) {
                if (survival != lastSurvival) {
                    lastSurvival = survival;
                    lastLog = (float)std::log(survival);
                }
                logSurvival = lastLog;
            }
        }
        riskByCell[cell] = risk;
        view[cell] = hasFlag ? 10 : shown ? (int)observed.cells[0][cell] : 9;
        safe[cell] = risk == 0;
        mines[cell] = risk == 1;
        flagged += hasFlag;
        unknown -= mines[cell];
        if (view[cell] < 11) input.planes[view[cell]][row][col] = 1;
        input.planes[11][row][col] = view[cell] >= 9 && (frontier[row] & bit);
        input.planes[12][row][col] = (float)riskByCell[cell];
        input.planes[13][row][col] = safe[cell] && view[cell] == 9;
        input.planes[14][row][col] = mines[cell];
        input.planes[15][row][col] = logSurvival;
    }
    const float global[]{(float)(paid / 216.0), (float)(position.remainingSafe() / 216.0),
                         (float)(unknown / 40.0), (float)(flagged / 40.0)};
    for (int i = 0; i < 4; ++i)
        for (int row = 0; row < 16; ++row) std::fill_n(input.planes[16 + i][row], 16, global[i]);

    candidates(observed, flags, board, moves);
    const int count = moves.size;
    input.features.resize(count);
    input.alive.resize(exact ? count : 0);
    state.alive.resize(count);
    state.pending.resize(count);
    int survivors = 0, chordCenter = -1;
    unsigned int hidden = 0, adjSafe = 0, adjMines = 0, adjFlags = 0;
    float nearbyRisk[8]{};
    for (int i = 0; i < count; ++i) {
        const Move &move = moves[i];
        const int cell = move.cell;
        const bool chord = move.kind == Move::Kind::Chord;
        Input::Features fields{};
        float *values = fields.scalars;
        values[0] = chord;
        values[1] = (float)move.clicks();
        bool possible = true;
        unsigned int check = 0;
        if (!chord) {
            values[2] = 1;
            values[3] = safe[cell];
            values[4] = (float)(1 - riskByCell[cell]);
            if (mines[cell]) {
                possible = position.basic.marks[0][cell] != Mark::F;
                check = 1;
            }
        } else {
            if (cell != chordCenter) {
                chordCenter = cell;
                hidden = adjSafe = adjMines = adjFlags = 0;
                const thrp::Board::Neighbors &near = neighbors[cell];
                for (int j = 0; j < near.count; ++j) {
                    const int at = near.cells[j];
                    nearbyRisk[j] = (float)riskByCell[at];
                    hidden |= (view[at] == 9) << j;
                    adjSafe |= safe[at] << j;
                    adjMines |= mines[at] << j;
                    adjFlags |= flags.test(at) << j;
                }
            }
            const unsigned int added = move.addFlags, opened = hidden & ~added;
            fields.revealMask = opened;
            values[3] = (opened & ~adjSafe) == 0;
            values[6] = added ? 1.f : 0.f;
            for (unsigned int bits = added; bits; bits &= bits - 1) {
                const float risk = nearbyRisk[std::countr_zero(bits)];
                values[5] += risk;
                values[6] = std::min(values[6], risk);
            }
            for (unsigned int bits = opened; bits; bits &= bits - 1) {
                const float risk = nearbyRisk[std::countr_zero(bits)];
                ++values[2];
                values[7] += risk;
                values[8] = std::max(values[8], risk);
            }
            const unsigned int placed = added | adjFlags;
            possible = (placed & adjSafe) == 0;
            check = placed & ~(adjSafe | adjMines);
        }
        state.alive[i] = possible;
        state.pending[i] = possible ? check : 0;
        if (exact) input.alive[i] = validate(position, positions, move, i, board, state);
        survivors += state.alive[i];
        input.features[i] = fields;
    }
    return survivors;
}

} // 命名空间 mss::thrp
