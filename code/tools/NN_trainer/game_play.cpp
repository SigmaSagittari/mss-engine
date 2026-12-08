#include "game_play.h"

#include "algo/thrp_engine/bruteforce/strategy.h"
#include "algo/thrp_engine/dom/dom.h"
#include "algo/thrp_engine/effboard_finder/eff_opening.h"
#include "algo/thrp_engine/move_proof/move_proof.h"
#include "core/assert.h"
#include "core/compiler.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <random>

namespace mss::nn_trainer {

using ObservedBoard = probability::ObservedBoard;
using Move = thrp::Move;

struct GamePlay::Workspace {
    Grid<char> layout;
    ObservedBoard::Result unopened;
    vector<ObservedBoard::Delta::Change> assumptions;
    std::random_device random;

    Workspace() : layout(16, 16, 0), unopened(16, 16, 40) {}
};

struct GamePlay::Match::State {
    Game game;
    U128 seed;
    int offset, limit;
    OpeningMode mode;

    State() : game(16, 16, 40, {}, {{probability::ShapeSolver::Config::Order::Auto}}),
              offset(0), limit(std::numeric_limits<int>::max()), mode(OpeningMode::Match) {}

    int paid() const { return game.clicks() + offset; }

    void begin(const Grid<char> &layout, const ObservedBoard::Result &unopened, OpeningMode openingMode, U128 gameSeed) {
        game.reset(layout, unopened);
        seed = gameSeed;
        offset = 0;
        limit = std::numeric_limits<int>::max();
        mode = openingMode;
        assert_(game.play(0, 0) >= 0, "首格不可打开");
    }

    void fail(const char *message) const {
        std::fprintf(stderr, "gameSeed=%016llx%016llx paid=%d\n", (unsigned long long)seed.hi, (unsigned long long)seed.lo, paid());
        assert_(false, message);
    }

    int threeBV(const Grid<char> &layout) const {
        const thrp::Board board(16, 16, 40);
        const vector<thrp::Board::Neighbors> &neighbors = board.neighbors();
        unsigned char digits[256], seen[256]{}, covered[256]{};
        for (int cell = 0; cell < 256; ++cell) {
            if (layout[0][cell]) {
                digits[cell] = 9;
                continue;
            }
            int digit = 0;
            const thrp::Board::Neighbors &near = neighbors[cell];
            for (int i = 0; i < near.count; ++i) digit += layout[0][near.cells[i]];
            digits[cell] = digit;
        }
        int bv = 0, queue[256];
        for (int cell = 0; cell < 256; ++cell) {
            if (digits[cell] || seen[cell]) continue;
            ++bv;
            int last = 1;
            queue[0] = cell;
            seen[cell] = 1;
            for (int i = 0; i < last; ++i) {
                const int zero = queue[i];
                covered[zero] = 1;
                const thrp::Board::Neighbors &near = neighbors[zero];
                for (int j = 0; j < near.count; ++j) {
                    const int at = near.cells[j];
                    covered[at] = 1;
                    if (!digits[at] && !seen[at]) {
                        seen[at] = 1;
                        queue[last++] = at;
                    }
                }
            }
        }
        for (int cell = 0; cell < 256; ++cell) bv += !layout[0][cell] && !covered[cell];
        return bv;
    }

    void apply(const Move &move) {
        if (paid() > limit) return;
        if (move.kind == Move::Kind::Open) assert_(game.play(move.cell % 16, move.cell / 16) >= 0, "单开不可执行");
        else if (move.kind == Move::Kind::Unflag) assert_(game.unflag(move.cell), "撤旗不可执行");
        else {
            assert_(move.kind == Move::Kind::Chord, "招法类型无效");
            const thrp::Board board(16, 16, 40);
            const thrp::Board::Neighbors &near = board.neighbors()[move.cell];
            for (int i = 0; i < near.count && paid() <= limit; ++i) {
                if (move.addFlags & (1 << i)) assert_(game.flag(near.cells[i]), "补旗不可执行");
                if (move.removeFlags & (1 << i)) assert_(game.unflag(near.cells[i]), "撤旗不可执行");
            }
            if (paid() <= limit) assert_(game.chord(move.cell), "双击不可执行");
        }
    }
};

struct GamePlay::Turn::State {
    vector<unsigned char> alive, pending;

    void chords(int cell, unsigned int available, int missing, unsigned int flags, vector<Move> &moves) {
        if (!missing) {
            moves.push_back({Move::Kind::Chord, cell, (unsigned char)flags});
            return;
        }
        const unsigned int high = std::bit_floor(available);
        const unsigned int lower = available ^ high;
        if (std::popcount(lower) >= missing) chords(cell, lower, missing, flags, moves);
        chords(cell, lower, missing - 1, flags | high, moves);
    }

    void candidates(const ObservedBoard::Result &board, const DynamicBitset &flags, const thrp::Board &dimensions, vector<Move> &moves) {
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
            if (missing >= 0 && missing < std::popcount(available)) chords(cell, available, missing, 0, moves);
        }
    }

    bool validate(Game &game, const Move &move, int index, const thrp::Board &board, vector<ObservedBoard::Delta::Change> &assumptions) {
        unsigned int mask = pending[index];
        if (!mask || !alive[index]) return alive[index];
        Position::State &position = game.position();
        assumptions.resize(0);
        if (move.kind == Move::Kind::Chord) {
            const thrp::Board::Neighbors &near = board.neighbors()[move.cell];
            for (; mask; mask &= mask - 1) {
                const int cell = near.cells[std::countr_zero(mask)];
                assumptions.push_back({cell, position.board.cells[0][cell], ObservedBoard::CellState::ForcedMine});
            }
        } else assumptions.push_back({move.cell, position.board.cells[0][move.cell], ObservedBoard::CellState::ForcedSafe});
        alive[index] = Position().countWays(position, assumptions, game.positions()) > 0;
        pending[index] = 0;
        return alive[index];
    }

    int build(Game &game, int paid, const Position::ProbabilityResult &probability, bool exact, Turn &turn,
              InferReservoir::Input &input, vector<ObservedBoard::Delta::Change> &assumptions) {
        using Mark = probability::Basic::Mark;
        Position::State &position = game.position();
        const ObservedBoard::Result &observed = position.board;
        const DynamicBitset &flags = game.flags();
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
        const float minLog = std::log(minSurvival);
        const long double freeRisk = probability.boxes.tCellProbability;
        const long double freeSurvival = std::max(minSurvival, 1 - freeRisk);
        const float freeLog = freeSurvival == 1 ? 0.f : freeSurvival == minSurvival ? minLog : std::log(freeSurvival);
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
                risk = solver.mineProbability(probability.boxes, game.positions().probabilities, cell, observed, position.basic, position.structure);
                const long double survival = std::max(minSurvival, 1 - risk);
                if (survival == minSurvival) logSurvival = minLog;
                else if (survival != 1) {
                    if (survival != lastSurvival) {
                        lastSurvival = survival;
                        lastLog = std::log(survival);
                    }
                    logSurvival = lastLog;
                }
            }
            riskByCell[cell] = risk;
            view[cell] = hasFlag ? 10 : (int)observed.cells[0][cell];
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

        vector<Move> &moves = turn.candidates;
        candidates(observed, flags, board, moves);
        const int count = moves.size;
        input.features.resize(count);
        input.alive.resize(exact ? count : 0);
        alive.resize(count);
        pending.resize(count);
        int survivors = 0, chordCenter = -1;
        unsigned int hidden = 0, adjSafe = 0, adjMines = 0, adjFlags = 0;
        float nearbyRisk[8]{};
        for (int i = 0; i < count; ++i) {
            const Move &move = moves[i];
            const int cell = move.cell;
            const bool chord = move.kind == Move::Kind::Chord;
            InferReservoir::Input::Features fields{};
            float *values = fields.scalars;
            values[0] = chord;
            values[1] = move.clicks();
            bool possible = true;
            unsigned int check = 0;
            if (!chord) {
                values[2] = 1;
                values[3] = safe[cell];
                values[4] = 1 - riskByCell[cell];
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
            alive[i] = possible;
            pending[i] = possible ? check : 0;
            if (exact) input.alive[i] = validate(game, move, i, board, assumptions);
            survivors += alive[i];
            input.features[i] = fields;
        }
        return survivors;
    }
};

MSS_NOINLINE GamePlay::Workspace &GamePlay::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

GamePlay::Match::Match() : state_(new State) {}
GamePlay::Match::~Match() { delete state_; }
Game::State GamePlay::Match::state() const { return state_->game.state(); }
const ObservedBoard::Result &GamePlay::Match::board() const { return state_->game.position().board; }
const DynamicBitset &GamePlay::Match::flags() const { return state_->game.flags(); }
int GamePlay::Match::paid() const { return state_->paid(); }
GamePlay::Turn::Turn() : state(new State) {}
GamePlay::Turn::~Turn() { delete state; }

GamePlay::Opening GamePlay::open(Match &match, OpeningMode mode) {
    Workspace &workspace = getWorkspace();
    Grid<char> &layout = workspace.layout;
    const ObservedBoard::Result &unopened = workspace.unopened;
    std::random_device &random = workspace.random;
    for (;;) {
        const U128 seed{(unsigned long long)random() << 32 | random(), (unsigned long long)random() << 32 | random()};
        layout.fill(0);
        Random generation(seed.lo, seed.hi);
        Minefield().generate(layout, 40, generation);
        if (layout[0][0]) continue;
        const EffOpening::Estimate estimate = EffOpening().estimate(layout, 160);
        const int bv = estimate.threeBV;
        const int budget = (100 * bv - 1) / 160;
        if (estimate.clicks > budget && !ThrPDom().minimum(layout, budget).found()) continue;
        match.state_->begin(layout, unopened, mode, seed);
        return {seed, bv};
    }
}

GamePlay::Opening GamePlay::open(Match &match, U128 seed) {
    Workspace &workspace = getWorkspace();
    Grid<char> &layout = workspace.layout;
    const ObservedBoard::Result &unopened = workspace.unopened;
    layout.fill(0);
    Random generation(seed.lo, seed.hi);
    Minefield().generate(layout, 40, generation);
    assert_(!layout[0][0], "回放种子的首格有雷");
    match.state_->begin(layout, unopened, OpeningMode::Match, seed);
    return {seed, match.state_->threeBV(layout)};
}

int GamePlay::open(Match &match, const Grid<char> &layout) {
    assert_(layout.rows() == 16 && layout.cols() == 16, "回放雷图须为 16×16");
    int mines = 0;
    for (int cell = 0; cell < 256; ++cell) {
        const char value = layout[0][cell];
        assert_(value == 0 || value == 1, "回放雷图须以 0 和 1 表示");
        mines += value;
    }
    assert_(mines == 40 && !layout[0][0], "回放雷图须为 40 雷，且首格安全");
    match.state_->begin(layout, getWorkspace().unopened, OpeningMode::Match, {});
    return match.state_->threeBV(layout);
}

void GamePlay::startRollout(Match &rollout, const Match &root, const bitMask<4> &mines, int worldBv, const Move &first) {
    Grid<char> &layout = getWorkspace().layout;
    layout.fill(0);
    mines.forEachSetBit([&](int cell) { layout[0][cell] = 1; });
    Match::State &state = *rollout.state_;
    state.game.reset(layout, root.board());
    state.seed = root.state_->seed;
    root.flags().forEachSetBit([&](int cell) { assert_(state.game.flag(cell), "采样根实旗不可重放"); });
    state.offset = root.paid() - state.game.clicks();
    state.limit = worldBv;
    state.mode = OpeningMode::Match;
    state.apply(first);
}

bool GamePlay::nextDecision(Match &match, Turn &turn, InferReservoir::Input &input) {
    return advance<false>(match, turn, input, nullptr);
}

bool GamePlay::nextDecision(Match &match, Turn &turn, InferReservoir::Input &input,
                            const std::function<void(const Move &, AutomaticSource)> &observe) {
    return advance<true>(match, turn, input, &observe);
}

template <bool Observe>
bool GamePlay::advance(Match &match, Turn &turn, InferReservoir::Input &input,
                       const std::function<void(const Move &, AutomaticSource)> *observe) {
    Match::State &state = *match.state_;
    Game &game = state.game;
    vector<ObservedBoard::Delta::Change> &assumptions = getWorkspace().assumptions;
    const bool exact = state.limit == std::numeric_limits<int>::max();
    auto apply = [&](const Move &move, AutomaticSource source) {
        state.apply(move);
        if constexpr (Observe) (*observe)(move, source);
    };
    while (game.state() == Game::State::Running && state.paid() <= state.limit) {
        Position::State &position = game.position();
        Position::Pool &positions = game.positions();
        const Position::ProbabilityResult probability = Position().analyzeProbability(position, positions);
        Move move = thrp::MoveProof().prove(position, positions, probability, game.flags());
        if (move.kind != Move::Kind::None) {
            apply(move, AutomaticSource::ProvedOptimal);
            continue;
        }
        if (state.mode == OpeningMode::Sample && position.remainingSafe() <= 20 && probability.totalWays <= 8) {
            const thrp::Strategy::Config config{{100, 0}, thrp::Scoring::Config::Mode::Exponential, 500};
            move = thrp::Strategy().solve(position, game.flags(), state.paid(), config).move();
            if (move.kind != Move::Kind::None) {
                apply(move, AutomaticSource::Endgame);
                continue;
            }
        }
        const int survivors = turn.state->build(game, state.paid(), probability, exact, turn, input, assumptions);
        if (survivors <= 0) state.fail("需要模型决策时没有存活候选");
        if (survivors > 1 || !exact) return true;
        for (int i = 0; i < (int)turn.candidates.size; ++i) {
            if (input.alive[i]) {
                apply(turn.candidates[i], AutomaticSource::ProvedOptimal);
                break;
            }
        }
    }
    return false;
}

int GamePlay::play(Match &match, Turn &scored) {
    assert_(scored.logits.size == scored.candidates.size, "模型输出招法数不符");
    Match::State &state = *match.state_;
    vector<ObservedBoard::Delta::Change> &assumptions = getWorkspace().assumptions;
    const thrp::Board board(16, 16, 40);
    for (;;) {
        int best = -1;
        for (int i = 0; i < (int)scored.candidates.size; ++i) {
            if (!std::isfinite(scored.logits[i])) state.fail("模型输出非有限值");
            if (scored.state->alive[i] && (best < 0 || scored.logits[i] > scored.logits[best])) best = i;
        }
        if (best < 0) state.fail("没有可执行的存活候选");
        const Move &move = scored.candidates[best];
        if (!scored.state->validate(state.game, move, best, board, assumptions)) continue;
        state.apply(move);
        return best;
    }
}

void GamePlay::play(Match &match, const Move &move) { match.state_->apply(move); }

} // 命名空间 mss::nn_trainer
