#include "game_play.h"

#include "algo/thrp_engine/bruteforce/bruteforce.h"
#include "algo/thrp_engine/dom/dom_solver.h"
#include "algo/thrp_engine/board_gen/eff_board_gen.h"
#include "algo/thrp_engine/base/three_bv.h"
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
    int limit;
    OpeningMode mode;

    State() : game(16, 16, 40, {}, {{probability::ShapeSolver::Config::Order::Auto}}),
              limit(std::numeric_limits<int>::max()), mode(OpeningMode::Match) {}

    int paid() const { return game.clicks(); }

    void begin(const Grid<char> &layout, const ObservedBoard::Result &unopened, OpeningMode openingMode, U128 gameSeed) {
        game.reset(layout, unopened);
        seed = gameSeed;
        limit = std::numeric_limits<int>::max();
        mode = openingMode;
        assert_(game.play(0, 0) >= 0, "首格不可打开");
    }

    void fail(const char *message) const {
        std::fprintf(stderr, "gameSeed=%016llx%016llx paid=%d\n", (unsigned long long)seed.hi, (unsigned long long)seed.lo, paid());
        assert_(false, message);
    }

    void apply(const Move &move) {
        if (paid() <= limit) move.apply(game);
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
const Position::State &GamePlay::Match::position() const { return state_->game.position(); }
const DynamicBitset &GamePlay::Match::flags() const { return state_->game.flags(); }
int GamePlay::Match::paid() const { return state_->paid(); }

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
        const thrp::EffBoardGen::Estimate estimate = thrp::EffBoardGen().estimate(layout, {160, 100});
        const int bv = estimate.threeBV;
        const int budget = (100 * bv - 1) / 160;
        if (estimate.clicks > budget && thrp::Dom().minimum(layout, budget) < 0) continue;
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
    return {seed, thrp::ThreeBV().threeBV(layout)};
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
    Workspace &workspace = getWorkspace();
    const ObservedBoard::Result &unopened = workspace.unopened;
    match.state_->begin(layout, unopened, OpeningMode::Match, {});
    return thrp::ThreeBV().threeBV(layout);
}

void GamePlay::startRollout(Match &rollout, const Match &root, const bitMask<4> &mines, int worldBv, const Move &first) {
    Workspace &workspace = getWorkspace();
    Grid<char> &layout = workspace.layout;
    layout.fill(0);
    mines.forEachSetBit([&](int cell) { layout[0][cell] = 1; });
    Match::State &state = *rollout.state_;
    state.game.reset(layout, root.board(), root.flags(), root.position().usedFlags, root.position().opens);
    state.seed = root.state_->seed;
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

    auto apply = [&](const Move &move, AutomaticSource source) {
        state.apply(move);
        if constexpr (Observe) (*observe)(move, source);
    };
    while (game.state() == Game::State::Running && state.paid() <= state.limit) {
        Position::State &position = game.position();
        Position::Pool &positions = game.positions();
        const Position::ProbabilityResult probability = Position().analyzeProbability(position, positions);
        thrp::MoveProof::Result proof;
        if (thrp::MoveProof().analyze(position, probability, positions.probabilities, proof)) {
            apply(proof.move, AutomaticSource::ProvedOptimal);
            continue;
        }
        if (state.mode == OpeningMode::Sample && position.remainingSafe() <= 20 && probability.totalWays <= 8) {
            const thrp::BruteForce::Config config{{thrp::Scoring::Config::Mode::ThrpGoal}, {1, 1}, 8, 0, 500};
            thrp::BruteForce::Result result;
            if (thrp::BruteForce().solve(position, positions, {}, config, result) && result.recommended >= 0) {
                apply(result.moves[result.recommended].move, AutomaticSource::Endgame);
                continue;
            }
        }
        Move unique;
        const int count = thrp::Network().prepare(position, positions, probability, {16, 16}, unique, input);
        if (!count) state.fail("没有存活候选");
        if (count == 1) {
            apply(unique, AutomaticSource::ProvedOptimal);
            continue;
        }
        turn.candidates.resize(count);
        for (int i = 0; i < count; ++i) turn.candidates[i] = input.moves[i].move;
        return true;
    }
    return false;
}

int GamePlay::play(Match &match, Turn &scored) {
    assert_(scored.logits.size == scored.candidates.size, "模型输出招法数不符");
    Match::State &state = *match.state_;
    int best = -1;
    for (int i = 0; i < (int)scored.candidates.size; ++i) {
        if (!std::isfinite(scored.logits[i])) state.fail("模型输出非有限值");
        if (best < 0 || scored.logits[i] > scored.logits[best]) best = i;
    }
    if (best < 0) state.fail("没有存活候选");
    state.apply(scored.candidates[best]);
    return best;
}

void GamePlay::play(Match &match, const Move &move) { match.state_->apply(move); }

} // 命名空间 mss::nn_trainer
