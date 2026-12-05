#pragma once

#include <array>
#include <bit>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

#include "algo/thrp_engine/board.h"
#include "algo/thrp_engine/move.h"
#include "game/game.h"
#include "world_pool.h"

namespace mss::nn_trainer {

inline constexpr int cells = 256;

inline void require(bool valid, std::string_view message) {
    if (!valid) throw std::runtime_error(std::string(message));
}

struct GameRunner {
    using View = std::array<unsigned char, cells>;
    using Observed = probability::ObservedBoard;
    using Changes = vector<Observed::Delta::Change>;

    struct Opening {
        std::unique_ptr<Game> game;
        U128 seed;
        int bv;
    };

    struct Candidate {
        thrp::Move move;
        unsigned char reveal;
        bool alive;
    };

    Position::Config positionConfig() { return {{probability::ShapeSolver::Config::Order::Auto}}; }

    template <typename Stop>
    Opening open(unsigned long long ordinal, unsigned long long seedOffset, bool highPotential,
                 const std::unordered_set<U128, U128Hash> &excluded, const Stop &stop) {
        Grid<char> layout(16, 16, 0);
        Random random(splitmix64(ordinal ^ 0x8f9fdbe6b7c00505ULL), splitmix64(seedOffset ^ 0x5dadbf0684be2411ULL));
        Minefield field;
        WorldPool worlds;
        U128 seed;
        int bv;
        for (;;) {
            if (stop()) return {nullptr, {}, 0};
            seed = field.safeSeed(cells, 40, {random.next(), random.next()}, 0);
            if (excluded.contains(seed)) continue;
            layout.fill(0);
            Random generation(seed.lo, seed.hi);
            field.generate(layout, 40, generation);
            bv = worlds.threeBV(layout);
            if (!highPotential || worlds.accepted(layout, bv)) break;
        }
        Opening opening{std::make_unique<Game>(layout, Observed::Result(16, 16, 40), positionConfig()), seed, bv};
        Game &game = *opening.game;
        for (int cell : {0, 15, 240, 255}) {
            if (game.state() != Game::State::Running) break;
            Position::State &position = game.position();
            Position::Pool &pool = game.positions();
            if (Observed().isNumber(position.board.cells[0][cell])) continue;
            const Position::ProbabilityResult p = Position().analyzeProbability(position, pool);
            if (probability::Probability().mineProbability(p.boxes, pool.probabilities, cell,
                    position.board, position.basic, position.structure) == 1) continue;
            require(game.play(cell % 16, cell / 16) >= 0, "开局角不可执行");
        }
        return opening;
    }

    // 实旗计入新 Game 的点击数，调用方用根已付点击与当前点击之差还原总点击。
    std::unique_ptr<Game> fork(const Observed::Result &board, const DynamicBitset &flags, const WorldPool::World &world) {
        Grid<char> layout(16, 16, 0);
        world.mines.forEachSetBit([&](int cell) { layout[0][cell] = 1; });
        std::unique_ptr<Game> game = std::make_unique<Game>(layout, board, positionConfig());
        flags.forEachSetBit([&](int cell) { require(game->flag(cell), "根实旗不可重放"); });
        return game;
    }

    // clickLimit 使用 Game 的点击坐标。累计超过上限后跳过招法或其剩余操作。
    void apply(Game &game, const thrp::Move &move, int clickLimit) {
        if (game.clicks() > clickLimit) return;
        using Kind = thrp::Move::Kind;
        if (move.kind == Kind::Open) require(game.play(move.cell % 16, move.cell / 16) >= 0, "单开不可执行");
        else if (move.kind == Kind::Unflag) require(game.unflag(move.cell), "撤旗不可执行");
        else {
            require(move.kind == Kind::Chord, "招法类型无效");
            int index = 0;
            forEachAdjacent(move.cell / 16, move.cell % 16, 16, 16, [&](int row, int col) {
                const int bit = 1 << index++;
                if (game.clicks() > clickLimit) return;
                const int cell = row * 16 + col;
                if (move.addFlags & bit) require(game.flag(cell), "补旗不可执行");
                if (move.removeFlags & bit) require(game.unflag(cell), "撤旗不可执行");
            });
            if (game.clicks() <= clickLimit) require(game.chord(move.cell), "双击不可执行");
        }
    }

    unsigned char outcome(const Game &game, int paid, int bv) {
        if (game.state() == Game::State::Lost) return 0;
        return game.state() == Game::State::Won && paid <= bv ? paid : 255;
    }

    void view(const Game &game, View &out) {
        const Observed::Result &board = game.position().board;
        const DynamicBitset &flags = game.flags();
        // 0–8 数字，9 未揭，10 实旗，11/12 必雷/必安，13/14 是已证格兼有实旗。
        for (int i = 0; i < cells; ++i) {
            const Observed::CellState state = board.cells[0][i];
            if (state == Observed::CellState::ForcedMine) out[i] = flags.test(i) ? 13 : 11;
            else if (state == Observed::CellState::ForcedSafe) out[i] = flags.test(i) ? 14 : 12;
            else out[i] = flags.test(i) ? 10 : (unsigned char)state;
        }
    }

    void restore(const View &view, Observed::Result &board, DynamicBitset &flags) {
        flags.resize(cells);
        for (int i = 0; i < cells; ++i) {
            const int value = view[i];
            if (value == 10 || value == 13 || value == 14) flags.set(i);
            if (value == 11 || value == 13) board.cells[0][i] = Observed::CellState::ForcedMine;
            else if (value == 12 || value == 14) board.cells[0][i] = Observed::CellState::ForcedSafe;
            else if (value <= 9) board.cells[0][i] = (Observed::CellState)value;
        }
    }

    // 按行优先列出候选，同格双击按补旗掩码升序。这里只按观测和实旗判断能否执行。
    void candidates(const Observed::Result &board, const DynamicBitset &flags, const thrp::Board &dimensions,
                    vector<thrp::Move> &moves) {
        const vector<thrp::Board::Neighbors> &neighbors = dimensions.neighbors();
        unsigned int reachable[16]{};
        for (int i = 0; i < cells; ++i) {
            const int digit = (int)board.cells[0][i];
            if (digit >= 1 && digit <= 8) reachable[i / 16] |= 1u << (i % 16);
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
        for (int i = 0; i < cells; ++i) {
            if (flags.test(i)) continue;
            const Observed::CellState value = board.cells[0][i];
            if (!Observed().isNumber(value)) {
                if (reachable[i / 16] & (1u << (i % 16))) moves.push_back({thrp::Move::Kind::Open, i});
                continue;
            }
            int missing = Observed().numberValue(value);
            if (!missing) continue;
            unsigned int available = 0;
            const thrp::Board::Neighbors &near = neighbors[i];
            for (int j = 0; j < near.count; ++j) {
                const int target = near.cells[j];
                if (flags.test(target)) --missing;
                else if (!Observed().isNumber(board.cells[0][target])) available |= 1u << j;
            }
            if (missing >= 0 && missing < std::popcount(available)) chords(i, available, missing, 0, moves);
        }
    }

    void include(const thrp::Move &move, vector<thrp::Move> &moves) {
        if (move.kind == thrp::Move::Kind::None) return;
        for (int i = 0; i < (int)moves.size; ++i) if (moves[i] == move) return;
        moves.push_back(move);
    }

    // 不确定旗在双击邻域掩码中标记。单开只检验目标格是否存在安全摆法。
    bool survives(Position::State &position, Position::Pool &positions, const thrp::Move &move,
                  unsigned int pending, const thrp::Board &dimensions, Changes &assumptions) {
        if (!pending) return true;
        assumptions.resize(0);
        if (move.kind == thrp::Move::Kind::Chord) {
            const thrp::Board::Neighbors &near = dimensions.neighbors()[move.cell];
            for (; pending; pending &= pending - 1) {
                const int cell = near.cells[std::countr_zero(pending)];
                assumptions.push_back({cell, position.board.cells[0][cell], Observed::CellState::ForcedMine});
            }
        } else assumptions.push_back({move.cell, position.board.cells[0][move.cell], Observed::CellState::ForcedSafe});
        return Position().countWays(position, assumptions, positions) > 0;
    }

    // 纯 CPU 策略只在保留根局面时做精确的存活检查。
    void rootCandidates(Game &game, const thrp::Move &anchor, std::vector<Candidate> &out) {
        Workspace &workspace = getWorkspace();
        vector<thrp::Move> &moves = workspace.moves;
        Changes &assumptions = workspace.assumptions;
        Position::State &position = game.position();
        Position::Pool &positions = game.positions();
        const DynamicBitset &flags = game.flags();
        const Observed::Result &board = position.board;
        const thrp::Board dimensions(16, 16, 40);
        candidates(board, flags, dimensions, moves);
        include(anchor, moves);
        const Position::ProbabilityResult p = Position().analyzeProbability(position, positions);
        probability::Probability solver;
        long double risk[cells];
        for (int i = 0; i < cells; ++i)
            risk[i] = solver.mineProbability(p.boxes, positions.probabilities, i, board, position.basic, position.structure);
        const vector<thrp::Board::Neighbors> &neighbors = dimensions.neighbors();
        out.clear();
        out.reserve(moves.size);
        for (int i = 0; i < (int)moves.size; ++i) {
            const thrp::Move &move = moves[i];
            unsigned char reveal = 0;
            unsigned int pending = 0;
            bool alive = true;
            if (move.kind == thrp::Move::Kind::Open && risk[move.cell] == 1) {
                alive = position.basic.marks[0][move.cell] != probability::Basic::Mark::F;
                pending = 1;
            } else if (move.kind == thrp::Move::Kind::Chord) {
                const thrp::Board::Neighbors &near = neighbors[move.cell];
                for (int i = 0; i < near.count; ++i) {
                    const int cell = near.cells[i], bit = 1 << i;
                    if ((move.removeFlags & bit) || (!(move.addFlags & bit) && !flags.test(cell))) {
                        if (!Observed().isNumber(board.cells[0][cell])) reveal |= bit;
                        continue;
                    }
                    if (risk[cell] == 0) alive = false;
                    else if (risk[cell] != 1) pending |= bit;
                }
            }
            out.push_back({move, reveal, alive && survives(position, positions, move, pending, dimensions, assumptions)});
        }
    }

  private:
    struct Workspace {
        vector<thrp::Move> moves;
        Changes assumptions;
    };

    MSS_NOINLINE Workspace &getWorkspace() {
        static thread_local Workspace workspace;
        return workspace;
    }

    void chords(int cell, unsigned int available, int missing, unsigned int flags, vector<thrp::Move> &moves) {
        if (!missing) {
            moves.push_back({thrp::Move::Kind::Chord, cell, (unsigned char)flags});
            return;
        }
        const unsigned int high = std::bit_floor(available);
        const unsigned int lower = available ^ high;
        if (std::popcount(lower) >= missing) chords(cell, lower, missing, flags, moves);
        chords(cell, lower, missing - 1, flags | high, moves);
    }
};

} // 命名空间 mss::nn_trainer

