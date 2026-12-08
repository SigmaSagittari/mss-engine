#include "game_play.h"

#include "algo/thrp_engine/bruteforce/strategy.h"
#include "algo/thrp_engine/dom/dom.h"
#include "algo/thrp_engine/effboard_finder/eff_opening.h"
#include "algo/thrp_engine/move_proof/move_proof.h"
#include "core/assert.h"
#include "core/compiler.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <random>

namespace mss::nn_trainer {

using ObservedBoard = probability::ObservedBoard;
using Move = thrp::Move;

struct GamePlay::Workspace {
    Grid<char> layout;
    ObservedBoard::Result unopened;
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
    thrp::NetworkFeatures::State candidates;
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
        const int survivors = thrp::NetworkFeatures().build(position, positions, game.flags(), state.paid(), probability, exact,
            turn.candidates, input, turn.state->candidates);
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
    const thrp::Board board(16, 16, 40);
    for (;;) {
        int best = -1;
        for (int i = 0; i < (int)scored.candidates.size; ++i) {
            if (!std::isfinite(scored.logits[i])) state.fail("模型输出非有限值");
            if (scored.state->candidates.alive[i] && (best < 0 || scored.logits[i] > scored.logits[best])) best = i;
        }
        if (best < 0) state.fail("没有可执行的存活候选");
        const Move &move = scored.candidates[best];
        if (!thrp::NetworkFeatures().validate(state.game.position(), state.game.positions(), move, best, board, scored.state->candidates)) continue;
        state.apply(move);
        return best;
    }
}

void GamePlay::play(Match &match, const Move &move) { match.state_->apply(move); }

} // 命名空间 mss::nn_trainer
