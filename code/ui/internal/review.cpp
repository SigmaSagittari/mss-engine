#include "ui/internal/review.h"

#include <algorithm>
#include <cmath>

#include "algo/thrp_engine/base/click_plans.h"
#include "algo/thrp_engine/dom/dom_solver.h"
#include "core/compiler.h"

namespace mss {

struct Review::Workspace {
    struct Board {
        thrp::Topology topology;
        thrp::ClickPlans::Frontier frontier;
        DynamicBitset safe, mines;
    } board;
    DynamicBitset island, visited, used;
    vector<int> queue, requested;
    vector<unsigned> singles, chords;
    DynamicBitset targets;
    vector<thrp::Move> plan;
    Position::Pool positions;
    thrp::BruteForce::Pool exact;
    winrate::AnytimeSearch::Pool search;
    ThrP::Result efficiency;
    WinRate::Result winRate;
};

MSS_NOINLINE Review::Workspace &Review::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

bool Review::next(Game &game, const vector<Action> &actions, int first, Frame &frame) {
    using Kind = Action::Kind;
    int decision = first;
    while (decision < actions.size && (actions[decision].kind == Kind::Flag || actions[decision].kind == Kind::Unflag))
        ++decision;

    auto execute = [&](int begin, int end) {
        for (int i = begin; i < end; ++i) {
            if (actions[i].kind == Kind::Flag) game.flag(actions[i].cell);
            else game.unflag(actions[i].cell);
        }
    };
    if (decision == actions.size) {
        execute(first, decision);
        return false;
    }
    const Action &action = actions[decision];
    if (action.kind == Kind::Open) {
        execute(first, decision);
        frame = {decision, decision, thrp::ClickPlans().open(action.cell).move};
        return true;
    }

    Workspace &workspace = getWorkspace();
    thrp::Topology &topology = workspace.board.topology;
    const probability::ObservedBoard::Result &board = game.position().board;
    topology.reset(board.cells.rows(), board.cells.cols());
    const span<const int> near = topology.adjacent(action.cell);
    int start = decision;
    int changed = 0;
    while (start > first) {
        const int cell = actions[start - 1].cell;
        int i = 0;
        while (i < near.size && near[i] != cell) ++i;
        if (i == near.size || (changed & (1 << i))) break;
        changed |= 1 << i;
        --start;
    }
    execute(first, start);
    // 后缀内每格互异，可直接用前缀执行后的实旗核对每一格。只折叠最后一段有效改旗。
    thrp::Move move(thrp::Move::Kind::Chord, action.cell, 0, 0);
    for (int j = decision - 1; j >= start; --j) {
        const Action &change = actions[j];
        const bool add = change.kind == Kind::Flag;
        if (game.flags().test(change.cell) == add) {
            execute(start, j + 1);
            start = j + 1;
            break;
        }
        const int bit = 1 << (std::find(near.begin(), near.end(), change.cell) - near.begin());
        if (add) move.addFlags |= bit;
        else move.removeFlags |= bit;
    }
    frame = {start, decision, move};
    return true;
}

bool Review::opening(const Position::State &position) {
    if (position.clicks()) return false;
    const Grid<probability::ObservedBoard::CellState> &cells = position.board.cells;
    for (int i = 0; i < cells.rows() * cells.cols(); ++i)
        if (cells[0][i] != probability::ObservedBoard::CellState::Hidden) return false;
    return true;
}

template <class Board>
void Review::prepare(const Position::State &source, Position::State &position, Position::Pool &positions, Board &board) {
    // 猜测策略可能写回必雷。独立建局，概率结果在本手内供筛选与引擎共用。
    position.flags = source.flags;
    position.usedFlags = source.usedFlags;
    position.opens = source.opens;
    Position().rebuild(position, positions);
    board.topology.reset(position.board.cells.rows(), position.board.cells.cols());
    thrp::ClickPlans().build(board.topology, position.board, board.frontier);
    const int count = board.topology.cellCount();
    board.safe.resize(count);
    board.safe.clear();
    board.mines.resize(count);
    board.mines.clear();
    const Position::ProbabilityResult probability = Position().analyzeProbability(position, positions);
    auto mark = [&](int cell) { board.safe.set(cell); };
    position.basic.safeCells(mark);
    Position().safeCells(position, probability, positions.probabilities, mark);
    for (int i = 0; i < count; ++i)
        if (position.basic.marks[0][i] == probability::Basic::Mark::F) board.mines.set(i);
    Position().mineCells(position, probability, positions.probabilities, [&](int cell) { board.mines.set(cell); });
}

// 未揭格（含必雷）直接相邻或共用已揭中心即连通。这样一面新旗能服务的所有
// 双击目标必在同一分量：中心若未揭则直接相邻，若已揭则通过该中心连接。
template <class Board>
void Review::islands(const Board &board, DynamicBitset &island) {
    const thrp::Topology &topology = board.topology;
    const DynamicBitset &hidden = board.frontier.hidden;
    Workspace &workspace = getWorkspace();
    DynamicBitset &visited = workspace.visited;
    vector<int> &queue = workspace.queue;
    visited.resize(hidden.size());
    visited.clear();
    island.resize(hidden.size());
    island.clear();
    board.safe.forEachSetBit([&](int seed) {
        if (visited.test(seed)) return;
        queue.clear();
        bool closed = true;
        auto visit = [&](int cell) {
            if (visited.test(cell) || !hidden.test(cell)) return;
            visited.set(cell);
            queue.push_back(cell);
            if (!board.safe.test(cell) && !board.mines.test(cell)) closed = false;
        };
        visit(seed);
        for (int i = 0; i < queue.size; ++i) {
            for (int n : topology.adjacent(queue[i])) {
                if (visited.test(n)) continue;
                if (hidden.test(n)) visit(n);
                else {
                    visited.set(n);
                    for (int other : topology.adjacent(n)) visit(other);
                }
            }
        }
        if (closed)
            for (int i = 0; i < queue.size; ++i) island.set(queue[i]);
    });
}

template <class Board>
int Review::cost(const Board &board, const Position::State &position, const DynamicBitset &island) {
    Workspace &workspace = getWorkspace();
    vector<thrp::Move> &plan = workspace.plan;
    thrp::Dom().plan(position, island, board.mines, plan);
    // 最优计划的每次双击恰好使用中心周围的全部真雷，跨招只收一次旗费。
    DynamicBitset &used = workspace.used;
    used = position.usedFlags;
    int clicks = (int)plan.size;
    for (int i = 0; i < plan.size; ++i) {
        if (plan[i].kind != thrp::Move::Kind::Chord) continue;
        for (int cell : board.topology.adjacent(plan[i].cell))
            if (board.mines.test(cell) && !used.test(cell)) {
                used.set(cell);
                ++clicks;
            }
    }
    return clicks;
}

// MoveProof 只发布首个证明。对玩家指定的另一招，直接检查其目标能否抵消单开、双击及新旗的费用。
template <class Board>
bool Review::local(const Board &board, const Position::State &position, const thrp::Move &move) {
    const thrp::Topology &topology = board.topology;
    const DynamicBitset &hidden = board.frontier.hidden, &mines = board.mines;
    auto possibleZero = [&](int cell) {
        if (!hidden.test(cell) || mines.test(cell)) return false;
        for (int n : topology.adjacent(cell))
            if (mines.test(n)) return false;
        return true;
    };
    auto eligible = [&](int cell) {
        if (!board.safe.test(cell) || possibleZero(cell)) return false;
        for (int n : topology.adjacent(cell))
            if (possibleZero(n)) return false;
        return true;
    };
    if (move.kind == thrp::Move::Kind::Open) {
        if (!eligible(move.cell)) return false;
        for (int center : topology.adjacent(move.cell))
            if (!mines.test(center))
                for (int n : topology.adjacent(center))
                    if (n != move.cell && hidden.test(n) && !mines.test(n)) return false;
        return true;
    }

    const span<const int> near = topology.adjacent(move.cell);
    Workspace &workspace = getWorkspace();
    DynamicBitset &targets = workspace.targets;
    targets.resize(hidden.size());
    targets.clear();
    int added = -1;
    const int digit = probability::ObservedBoard().numberValue(position.board.cells[0][move.cell]);
    if (!digit) return false;
    for (int i = 0; i < near.size; ++i) {
        const int n = near[i];
        if (!hidden.test(n)) continue;
        const bool flag = (move.addFlags & (1 << i)) || (position.flags.test(n) && !(move.removeFlags & (1 << i)));
        if (flag != mines.test(n)) return false;
        if (!flag) {
            if (possibleZero(n)) return false;
            targets.set(n);
        } else if (!position.usedFlags.test(n)) {
            if (added >= 0) return false;
            added = n;
        }
    }
    auto outside = [&](int cell) { return hidden.test(cell) && !mines.test(cell) && !targets.test(cell); };
    auto extends = [&](int center) {
        for (int n : topology.adjacent(center))
            if (outside(n)) return true;
        return false;
    };
    auto pays = [&](int center) {
        for (int m : topology.adjacent(center)) {
            if (m == added) return true;
            if (!mines.test(m) || position.usedFlags.test(m)) continue;
            const span<const int> adjacent = topology.adjacent(m);
            if (std::none_of(adjacent.begin(), adjacent.end(), [&](int c) { return !mines.test(c) && extends(c); })) return true;
        }
        return false;
    };

    // 记录每种原操作可能支付的目标。需要新旗时找两个无法由同一次廉价操作支付的目标。
    vector<unsigned> &singles = workspace.singles, &chords = workspace.chords;
    if (added >= 0) {
        singles.resize(hidden.size());
        chords.resize(hidden.size());
        std::fill_n(singles.data, singles.size, 0u);
        std::fill_n(chords.data, chords.size, 0u);
    }
    unsigned valid = 0;
    for (int i = 0; i < near.size; ++i) {
        const int target = near[i];
        if (!targets.test(target) || !eligible(target)) continue;
        unsigned separate = valid;
        auto charge = [&](int cell, bool chord) {
            if (added < 0) return;
            unsigned &seen = chord ? chords[cell] : singles[cell];
            if ((separate & seen) && (!chord || !pays(cell))) separate &= ~seen;
            seen |= 1u << i;
        };
        auto witness = [&]() {
            charge(target, false);
            for (int center : topology.adjacent(target)) {
                if (mines.test(center)) continue;
                charge(center, true);
                if (!extends(center)) continue;
                if (!targets.test(center)) return false;
                charge(center, false);
                // 原双击还要负责外围时，改查揭开中心本身的那一击能否省下。
                for (int other : topology.adjacent(center)) {
                    if (mines.test(other)) continue;
                    const span<const int> adjacent = topology.adjacent(other);
                    for (int n : topology.adjacent(center)) {
                        if (!outside(n) || n == other || std::find(adjacent.begin(), adjacent.end(), n) != adjacent.end()) continue;
                        if (possibleZero(other) || extends(other)) return false;
                        charge(other, true);
                        break;
                    }
                }
            }
            return true;
        };
        if (!witness()) continue;
        if (added < 0 || separate) return true;
        valid |= 1u << i;
    }
    return false;
}

Review::Difficulty Review::difficulty(int rows, int cols, int mines) const {
    if (rows == 9 && cols == 9 && mines == 10) return Difficulty::Beginner;
    if (rows == 16 && cols == 16 && mines == 40) return Difficulty::Intermediate;
    if (rows == 16 && cols == 30 && mines == 99) return Difficulty::Expert;
    return Difficulty::Unsupported;
}

template <class Result>
void Review::grade(const thrp::Move &move, Result &result, double tolerance, const Thresholds &thresholds) {
    vector<Candidate> &moves = result.candidates;
    if (!moves.size) return;
    std::sort(moves.data, moves.data + moves.size, [](const Candidate &a, const Candidate &b) {
        return a.score == b.score ? a.move < b.move : a.score > b.score;
    });
    for (int i = 0; i < moves.size; ++i) {
        if (moves[i].move != move) continue;
        result.hasLoss = true;
        const double loss = moves[0].score - moves[i].score;
        result.loss = loss;
        result.grade = classify(loss, moves.size > 1 ? moves[0].score - moves[1].score : 0, tolerance, thresholds);
        return;
    }
}

Review::Grade Review::classify(long double loss, long double lead, double tolerance, const Thresholds &thresholds) {
    if (loss <= tolerance) return lead >= thresholds.great ? Grade::Great : Grade::Best;
    if (loss >= thresholds.blunder) return Grade::Blunder;
    if (loss >= thresholds.mistake) return Grade::Mistake;
    if (loss >= thresholds.inaccurate) return Grade::Inaccurate;
    return Grade::Good;
}

void Review::analyze(Game &game, const thrp::Move &move, const ThrP::Config &config, EfficiencyResult &result) {
    efficiency(game, move, config, nullptr, result);
}

void Review::analyze(Game &game, const thrp::Move &move, const ThrP::Config &config, const thrp::Network::Model &model,
                     EfficiencyResult &result) {
    efficiency(game, move, config, &model, result);
}

void Review::efficiency(Game &game, const thrp::Move &move, const ThrP::Config &config, const thrp::Network::Model *model,
                        EfficiencyResult &result) {
    using Engine = ThrP::Result::Engine;
    using Kind = EfficiencyResult::Island::Kind;
    const Cancellation::Check check;
    result = EfficiencyResult();
    const Position::State &position = game.position();
    const Difficulty level = difficulty(position.board.cells.rows(), position.board.cells.cols(), position.board.totalMines);
    if (level == Difficulty::Unsupported) return;
    const Thresholds points = level == Difficulty::Beginner ? Thresholds{1, 0.2L, 0.5L, 1} : Thresholds{1, 0.5L, 1, 2};
    if (opening(position)) {
        result.grade = Grade::Opening;
        return;
    }

    Workspace &workspace = getWorkspace();
    Workspace::Board &board = workspace.board;
    Position::Pool &positions = workspace.positions;
    Position::State state(position.board, position.config());
    prepare(position, state, positions, board);
    DynamicBitset &island = workspace.island;
    islands(board, island);
    EfficiencyResult::Island &info = result.island;
    if (island.any()) {
        info.before = cost(board, position, island);
        if (!check.running()) return;
        bool inside = island.test(move.cell);
        if (move.kind == thrp::Move::Kind::Chord) {
            const span<const int> near = board.topology.adjacent(move.cell);
            for (int i = 0; i < near.size; ++i)
                if (island.test(near[i]) && (!position.flags.test(near[i]) || (move.removeFlags & (1 << i)))) inside = true;
        }
        if (inside) {
            info.kind = Kind::Inside;
            info.spent = move.clicks(position);
            Game trial(game.mines(), position.board, position.flags, position.usedFlags, position.opens, position.config());
            move.apply(trial);
            for (int cell = 0; cell < island.size(); ++cell)
                if (probability::ObservedBoard().isNumber(trial.position().board.cells[0][cell])) island.reset(cell);
            info.after = cost(board, trial.position(), island);
            result.grade = info.spent + info.after > info.before ? Grade::Blunder : Grade::Best;
            return;
        }
        info.kind = Kind::Skipped;
    }

    if (info.kind == Kind::Skipped) {
        island.forEachSetBit([&](int cell) {
            if (board.mines.test(cell)) return;
            const auto [row, col] = state.board.pos(cell);
            state.board.cells[row][col] = (probability::ObservedBoard::CellState)game.number(col, row);
            state.flags.reset(cell);
        });
        state.opens += info.before;
        Position().rebuild(state, positions);
    }
    ThrP::Result &answer = workspace.efficiency;
    thrp::BruteForce::Pool &search = workspace.exact;
    if (model) ThrP().start(state, positions, config, move, *model, search, answer);
    else {
        vector<int> &requested = workspace.requested;
        requested.clear();
        ThrP().start(state, positions, config, requested, search, answer);
    }
    if (!check.running()) return;
    result.engine = answer.engine;
    if (answer.engine == Engine::MoveProof) {
        const thrp::Move &proof = answer.moveProof->move;
        result.candidates.push_back({proof, false, 0});
        result.proved = move == proof;
        if (!result.proved && answer.moveProof->kind == thrp::MoveProof::Result::Kind::LocalCheck) {
            if (info.kind == Kind::Skipped) {
                board.safe.andNot(island);
                thrp::ClickPlans().build(board.topology, state.board, board.frontier);
            }
            result.proved = local(board, state, move);
            if (result.proved) result.candidates.push_back({move, false, 0});
        }
        if (result.proved) result.grade = Grade::Best;
    } else if (answer.engine == Engine::JavaSafeEff) {
        const thrp::Move &chosen = answer.javaSafeEff->move;
        result.candidates.push_back({chosen, false, 0});
        if (move == chosen) result.grade = Grade::Best;
    } else if (answer.engine == Engine::Network) {
        const vector<thrp::Network::Result::Score> &moves = answer.network->moves;
        for (int i = 0; i < moves.size; ++i) result.candidates.push_back({moves[i].move, true, moves[i].score});
        grade(move, result, 0, points);
    } else if (answer.engine == Engine::BruteForce) {
        result.scoring = answer.bruteForce->scoring;
        const unsigned long long limit = config.exact->queryLimit;
        ThrP().advance(limit ? limit : ~0ULL, search, answer);
        search.clear();
        thrp::BruteForce::Result &exact = *answer.bruteForce;
        if (!check.running() || exact.recommended < 0) return;
        const thrp::BruteForce::Result::Move best = exact.moves[exact.recommended];
        const bool probability = result.scoring.probability();
        if (best.move == move) {
            result.candidates.push_back({move, true, (double)best.score});
            result.hasLoss = true;
            result.loss = 0;
            result.grade = Grade::Best;
            return;
        }
        thrp::BruteForce solver;
        if (!solver.startMoves(state, positions, {&move, 1}, *config.exact, search, exact)) return;
        solver.advanceTo(limit ? limit : ~0ULL, best.completed, search, exact);
        search.clear();
        if (!check.running()) return;
        if (exact.recommended < 0 || exact.moves[exact.recommended].completed != best.completed) {
            result.candidates.push_back({best.move, true, (double)best.score});
            return;
        }
        const thrp::BruteForce::Result::Move &played = exact.moves[exact.recommended];
        const long double gap = probability ? (long double)(best.won - played.won) / exact.totalLayouts
                                            : best.logDifference(played);
        const long double loss = std::max(0.L, gap);
        result.grade = classify(loss, std::abs(gap), 0, probability ? Thresholds{0.05L, 0.02L, 0.07L, 0.15L} : points);
        result.hasLoss = true;
        result.loss = (double)loss;
        result.candidates.push_back({best.move, true, (double)best.score});
        result.candidates.push_back({played.move, true, (double)played.score});
        if (gap < 0) std::swap(result.candidates[0], result.candidates[1]);
    }
}

void Review::analyze(Game &game, const thrp::Move &move, const WinRate::Config &config, WinRateResult &result) {
    using Engine = WinRate::Result::Engine;
    result = WinRateResult();
    const Position::State &position = game.position();
    if (opening(position)) {
        result.grade = Grade::Opening;
        return;
    }
    Workspace &workspace = getWorkspace();
    Workspace::Board &board = workspace.board;
    Position::Pool &positions = workspace.positions;
    Position::State state(position.board, position.config());
    prepare(position, state, positions, board);
    if (board.safe.any()) {
        result.engine = Engine::Safe;
        result.hasSafe = true;
        board.safe.forEachSetBit([&](int cell) {
            result.candidates.push_back({thrp::ClickPlans().open(cell).move, false, 0});
        });
        if (move.kind == thrp::Move::Kind::Open) result.playedSafe = board.safe.test(move.cell);
        else {
            result.playedSafe = true;
            const span<const int> near = board.topology.adjacent(move.cell);
            for (int i = 0; i < near.size; ++i) {
                const int n = near[i];
                if (!board.frontier.hidden.test(n)) continue;
                const bool flag = (move.addFlags & (1 << i)) || (position.flags.test(n) && !(move.removeFlags & (1 << i)));
                if (flag == board.safe.test(n)) result.playedSafe = false;
            }
        }
        result.grade = result.playedSafe ? Grade::Best : Grade::Blunder;
        return;
    }

    WinRate::Result &answer = workspace.winRate;
    winrate::AnytimeSearch::Pool &search = workspace.search;
    vector<int> &requested = workspace.requested;
    WinRate::Config eval = config;
    if (eval.exact.hasValue()) eval.exact->rootMode = winrate::BruteForce::Config::RootMode::All;
    bool found = false;
    auto add = [&](int cell, long double score) {
        if (cell == move.cell) found = true;
        result.candidates.push_back({thrp::ClickPlans().open(cell).move, true, (double)score});
    };
    requested.clear();
    const Cancellation::Check check;
    for (;;) {
        WinRate().start(state, positions, eval, requested, search, answer);
        if (!check.running()) return;
        if (!requested.size) result.engine = answer.engine;
        if (answer.engine == Engine::Anytime) {
            const optional<long long> &budget = eval.anytime->recommendationBudget;
            if (budget.hasValue() && *budget > 0) WinRate().advance(state, positions, *budget, search, answer);
            search.clear();
            const vector<winrate::AnytimeSearch::Result::Move> &moves = answer.anytime->moves;
            for (int i = 0; i < moves.size; ++i) add(moves[i].cell, moves[i].value);
        } else if (answer.engine == Engine::BruteForce) {
            const winrate::BruteForce::Result &exact = *answer.bruteForce;
            for (int i = 0; i < exact.moves.size; ++i) add(exact.moves[i].cell, (long double)exact.moves[i].wins / exact.layouts);
        } else if (answer.engine == Engine::LowRisk) {
            const vector<winrate::LowRisk::Score> &moves = answer.lowRisk->moves;
            for (int i = 0; i < moves.size; ++i) add(moves[i].cell, moves[i].safety);
        }
        if (move.kind != thrp::Move::Kind::Open || found) break;
        if (requested.size) {
            add(move.cell, 0);
            break;
        }
        requested.push_back(move.cell);
    }
    grade(move, result, 1e-9, {0.05, 0.02, 0.07, 0.15});
}

} // 命名空间 mss
