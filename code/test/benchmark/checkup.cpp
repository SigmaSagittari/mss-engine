// 对拍入口。用当前版生成一次操作流，两版从标准输入回放相同雷图与逐手动作。
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "core/algorithm/neighbors.h"
#include "game/game.h"
#if __has_include("algo/thrp_engine/dom/dom_solver.h")
#include "algo/thrp_engine/dom/dom_solver.h"
#else
#include "algo/thrp_engine/dom/dom.h"
#endif
#include "algo/thrp_engine/move_proof/move_proof.h"
#include "algo/winrate_engine/bruteforce/bruteforce.h"
#include "algo/winrate_engine/strategy/anytime_search/anytime_search.h"
#ifdef MSS_017
#include "algo/thrp_engine/bruteforce/strategy.h"
#include "algo/thrp_engine/strategy/java_safeeff/java_safeeff.h"
#include "algo/thrp_engine/strategy/nn/features.h"
#else
#include "ui/internal/review.h"
#include "algo/thrp_engine/board_gen/eff_board_gen.h"
#include "algo/winrate_engine/bruteforce/cache.h"
#endif

using namespace mss;
using Clock = std::chrono::steady_clock;
using Move = thrp::Move;

// 临时编译副本在根筛、建表、递归入口与余击回退处计数。
struct Checkup {
    Clock::time_point start, plan;
    long long root, joint, tables, nodes, dom, pricing, scans;
    int complete, optimum, builds;
    long long elapsed(Clock::time_point from) const {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - from).count();
    }
};
extern Checkup counters;
#ifndef MSS_COUNTERS
Checkup counters{};

int main(int argc, char **argv) {
    const Position::Config config{{probability::ShapeSolver::Config::Order::Auto}};
    const Clock::time_point start = Clock::now();
    const int seconds = 1800;
    const char *levels[] = {"Beg", "Int", "Exp"};
    using Exact = winrate::BruteForce;
    using Anytime = winrate::AnytimeSearch;
    using namespace thrp;
#ifndef MSS_017
    if ((argc == 2 || argc == 3) && !std::strcmp(argv[1], "generate")) {
        int scale = argc == 3 ? std::atoi(argv[2]) : 1;
        assert_(scale > 0 && scale <= 2147483647 / 50, "无效倍数");
        for (int stream = 0; stream < 2; ++stream) for (int d = 0; d < 3; ++d) {
            int rows = d ? 16 : 9, cols = d == 2 ? 30 : rows, mines = d == 2 ? 99 : d ? 40 : 10;
            int maxGames = (stream ? 40 : 50 - 10 * d) * scale;
            U128 next{(unsigned)(77 + 1000 * d), 1};
            for (int i = 0; i < maxGames; ++i) {
                assert_(Clock::now() - start < std::chrono::seconds(seconds), "生成超时");
                EffBoardGen::Result field;
                U128 seed{(unsigned)(77 + 1000 * d + i), 1};
                Game random(rows, cols, mines, seed, config);
                if (stream) random.generate(0);
                else {
                    bool found = EffBoardGen().find(rows, cols, mines, next, {{200 - d * 20, 100}, 0}, field,
                        [&](const EffBoardGen::Progress &) { return Clock::now() - start < std::chrono::seconds(seconds); });
                    assert_(found, "效率找盘超时");
                    next = field.nextSeed;
                    seed = field.seed;
                }
                Game game(stream ? random.mines() : field.mines, config);
                int first = stream ? 0 : field.opening[0];
                std::printf("%d %d %d %llu %llu %d ", stream, d, i, (unsigned long long)seed.lo, (unsigned long long)seed.hi, first);
                for (int j = 0; j < rows * cols; ++j) std::putchar('0' + game.mines()[0][j]);
                game.play(first % cols, first / cols);
                while (game.state() == Game::State::Running) {
                    Position::State &p = game.position();
                    Position::Pool &q = game.positions();
                    Move move;
                    bool guess = false;
                    if (stream) {
                        winrate::Safe::Result safe;
                        guess = !winrate::Safe().analyze(p, q, safe);
                        if (guess) {
                            Position::ProbabilityResult pr = Position().analyzeProbability(p, q);
                            winrate::LowRisk().recommend(p, pr, q.probabilities, safe.cells);
                        }
                        move = Move(Move::Kind::Open, safe.cells[0], 0, 0);
                    } else {
                        Position::ProbabilityResult pr = Position().analyzeProbability(p, q);
                        MoveProof::Result proof;
                        JavaSafeEff::Result java;
                        if (MoveProof().analyze(p, pr, q.probabilities, proof)) move = proof.move;
                        else {
                            bool ok = JavaSafeEff().analyze(p, q, pr, {}, java);
                            assert_(ok, "无效率招法");
                            move = java.move;
                        }
                    }
                    std::printf(" %d %d %d %d", move.cell, guess ? 2 : move.kind == Move::Kind::Chord, move.addFlags, move.removeFlags);
                    bool applied = move.apply(game);
                    assert_(applied, "无法执行推荐");
                }
                std::printf(" -1 %d\n", (int)game.state());
            }
        }
        // #pk4MILyb29glSUMb_ice5R7lBtYA，首格保护 2，实际单开 26。
        Game pk(9, 9, 10, {9441848463180826962ULL, 5820620535649355705ULL}, config);
        pk.generate(2);
        std::printf("2 0 0 9441848463180826962 5820620535649355705 26 ");
        for (int j = 0; j < 81; ++j) std::putchar('0' + pk.mines()[0][j]);
        std::puts(" 0 0 0 0 -1 0");
        return 0;
    }
    // 仅容纳首块，填满后淘汰浅记录。核实深记录和更紧上界保留。
    winrate::Cache cache(8192, 1);
    for (unsigned i = 0; i < 256; ++i) cache.store({i, 0}, i + 1, 1 + i % 2);
    cache.store({256, 0}, -9, 3);
    cache.store({256, 0}, -6, 3);
    assert_(cache.find({0, 0}) == 0 && cache.find({1, 0}) == 2 && cache.find({256, 0}) == -6, "淘汰错误");
#endif
    // 长局整批超时时，按轮回放同一局。各项仍保留原定采样次数。
    int round = argc == 3 && !std::strcmp(argv[1], "round") ? std::atoi(argv[2]) : 0;
    int stream, d, i, first;
    unsigned long long lo, hi;
    char bits[481];
    int games = 0, won = 0, lost = 0;
    while (std::scanf("%d%d%d%llu%llu%d%480s", &stream, &d, &i, &lo, &hi, &first, bits) == 7) {
        int rows = d ? 16 : 9, cols = d == 2 ? 30 : rows, gate = 200 - d * 20;
        Grid<char> mines(rows, cols, 0);
        for (int j = 0; j < rows * cols; ++j) mines[0][j] = bits[j] - '0';
        Game game(mines, probability::ObservedBoard::Result(rows, cols, d == 2 ? 99 : d ? 40 : 10), config);
        game.play(first % cols, first / cols);
        int cell, kind, add, remove;
        for (int h = 1; ; ++h) {
            if (Clock::now() - start >= std::chrono::seconds(seconds)) return 124;
            assert_(std::scanf("%d", &cell) == 1, "操作流截断");
            if (cell < 0) break;
            assert_(std::scanf("%d%d%d", &kind, &add, &remove) == 3, "操作不完整");
            Position::State &p = game.position();
            Position::Pool &q = game.positions();
            auto emit = [&](const char *name, double ns, bool active, long long value, long long nodes = 0, long long calls = 0) {
                std::printf("%s %s%d-%d-%d %.3f %d %lld %lld %lld\n", name, levels[d], i, h, stream, ns, active, value, nodes, calls);
            };
            if (stream != 1 || kind == 2) {
                Clock::time_point t = Clock::now();
                Position::ProbabilityResult pr = Position().analyzeProbability(p, q);
                long double ways = pr.totalWays;
                if (stream != 1) emit("Probability", counters.elapsed(t), true, std::llround(std::log(ways) * 1e8L));
                if (stream == 1 && ways > 20000) {
                    if (round <= 1) {
                        Anytime::Config cfg{6, 3, 1, 100, {}, {}};
                        cfg.risk = Anytime::Config::Risk{100, 15};
                        Anytime::Pool pool;
#ifdef MSS_017
                        winrate::WinRateResult r;
#else
                        Anytime::Result r;
#endif
                        long long total = 0;
                        for (int j = 0; j < 7; ++j) {
                            t = Clock::now();
                            Anytime().start(p, q, cfg, {}, pool, r);
                            Anytime().advance(p, q, 500, pool, r);
                            total += counters.elapsed(t);
#ifdef MSS_017
                            pool.clear(q);
#endif
                        }
#ifdef MSS_017
                        int best = r.recommendedFirst;
#else
                        int best = r.recommended;
#endif
                        emit("Anytime", total / 7.0, r.nodes > 0, best < 0 ? -1 : r.moves[best].cell, r.nodes, r.completedDepth);
                    }
                } else if (stream == 1) {
                    int reference = -1;
                    for (int mode = 0; mode < 5; ++mode) {
                        const char *names[] = {"1T", "4T", "16MiB", "256MiB", "1MiB"};
                        int threads = mode ? 4 : 1;
#ifdef MSS_017
                        winrate::BruteForceType::Result r;
                        Exact::Config cfg{20001, threads, Exact::Config::RootMode::Best};
#else
                        unsigned long long bytes[] = {0, 0, 16 << 20, 256 << 20, 1 << 20};
                        Exact::Result r;
                        Exact::Config cfg{20001, threads, Exact::Config::RootMode::Best, bytes[mode]};
#endif
                        int reps = ways < 4096 ? 21 : 11;
                        if (round > reps) break;
                        if (round) reps = 1;
                        long long total = 0;
                        for (int j = 0; j < reps; ++j) {
                            t = Clock::now();
                            bool solved = Exact().solve(p, q, {}, cfg, r);
                            total += counters.elapsed(t);
                            assert_(solved && r.layouts == std::llround(ways) && r.moves.size, "残局枚举差异");
                            int score = r.moves[0].wins * 512 + r.moves[0].cell;
                            if (reference < 0) reference = score;
                            assert_(reference == score, "线程或内存限额改变答案");
                            if (d == 2 && i == 34 && h == 171)
                                assert_(r.layouts == 15210 && score == 11190 * 512 + 379, "回归盘变化");
                        }
                        emit(names[mode], (double)total / reps, r.nodes > 0, reference, r.nodes, r.layouts);
                    }
                } else {
                    if (!stream) {
                        if (h == 1) {
                            t = Clock::now();
#ifdef MSS_017
                            int clicks = ThrPDom().minimum(mines, rows * cols * 2).clicks;
#else
                            int clicks = Dom().minimum(mines);
#endif
                            emit("Dom", counters.elapsed(t), true, clicks);
                        }
                        t = Clock::now();
#ifdef MSS_017
                        Move proof = MoveProof().prove(p, q, pr, game.flags());
                        emit("MoveProof", counters.elapsed(t), proof.cell >= 0, proof.cell);
                        t = Clock::now();
                        Move java = JavaSafeEff().analyze(p, q, pr, game.flags());
                        emit("JavaSafeEff", counters.elapsed(t), java.cell >= 0, java.cell);
                        if (d == 1) {
                            NetworkFeatures::Input input;
                            NetworkFeatures::State state;
                            vector<Move> moves;
                            t = Clock::now();
                            int count = NetworkFeatures().build(p, q, game.flags(), game.clicks(), pr, true, moves, input, state);
                            emit("Network", counters.elapsed(t), count > 0, count);
                        }
#else
                        MoveProof::Result proof;
                        bool proved = MoveProof().analyze(p, pr, q.probabilities, proof);
                        emit("MoveProof", counters.elapsed(t), proved, proved ? proof.move.cell : -1);
                        Network::Decision decision;
                        Move unique;
                        t = Clock::now();
                        int count = Network().prepare(p, q, pr, {rows, cols}, unique, decision);
                        emit("Network", counters.elapsed(t), count > 0, count);
                        JavaSafeEff::Result java;
                        t = Clock::now();
                        bool ok = JavaSafeEff().analyze(p, q, pr, {}, java);
                        const long long javaTime = counters.elapsed(t);
                        const bool safe = ok && java.source == JavaSafeEff::Result::Source::SafeEff;
                        // 第四个数值列标记实际走过的 WinRate 后备路径，空返回也保留。
                        emit("JavaSafeEff", javaTime, safe, ok ? java.move.cell : -1, !safe);
                        Review::EfficiencyResult review;
                        t = Clock::now();
                        Review().analyze(game, Move(kind ? Move::Kind::Chord : Move::Kind::Open, cell, add, remove),
                                         ThrP::Config(JavaSafeEff::Config{}), review);
                        emit("Review", counters.elapsed(t), review.grade != Review::Grade::Unknown, (int)review.grade);
#endif
                    }
                    if (ways <= 100000) {
                        unsigned long long budget = stream == 2 ? ~0ULL : 1000;
                        counters = {};
                        counters.start = Clock::now();
#ifdef MSS_017
                        Strategy::Result r = Strategy().solve(p, game.flags(), game.clicks(),
                            {{gate, 256 << 20}, Scoring::Config::Mode::Exponential, budget});
                        long long eligible = r.eligible;
                        int best = r.move().cell;
#else
                        BruteForce::Pool pool;
                        BruteForce::Result r;
                        BruteForce().start(p, q, {}, {{Scoring::Config::Mode::ExpScore}, {gate, 100}, 100000, 256 << 20, budget}, pool, r);
                        counters.root = counters.elapsed(counters.start);
                        // 查询之间可展开大量节点。到时保留已发布批次，另列超时盘。
                        bool completed = true;
                        if (pool.searching()) {
                            Clock::time_point deadline = Clock::now() + std::chrono::seconds(60);
                            completed = BruteForce().advance(budget, pool, r, [&] { return Clock::now() < deadline; });
                        }
                        long long eligible = r.eligibleLayouts;
                        int best = r.recommended < 0 ? -1 : r.moves[r.recommended].move.cell;
#endif
                        long long total = counters.elapsed(counters.start);
#ifndef MSS_017
                        if (!completed) emit("Timeout", total, false, eligible, counters.nodes, r.queries);
#endif
                        emit("Root", counters.root, eligible > 0, eligible);
                        emit("JointFilter", counters.joint, eligible > 0, eligible);
                        emit("PlanTable", counters.tables, counters.builds, counters.complete, counters.optimum, counters.builds);
                        emit("Estimate", counters.pricing, counters.scans > 0, 0, counters.scans);
                        if (counters.nodes)
                            emit("Search", total - counters.root - counters.tables, true, best, counters.nodes, counters.dom);
                        emit("ThrP", total, counters.nodes > 0, eligible, r.queries, best);
                        if (stream == 2) assert_(eligible == 138 && std::llround(ways) == 95004, "原盘达标数变化");
                    }
                }
            }
            if (stream == 2) continue;
            if (kind == 1) {
                int bit = 1;
                forEachAdjacent(cell / cols, cell % cols, rows, cols, [&](int y, int x) {
                    if (add & bit) game.flag(y * cols + x);
                    if (remove & bit) game.unflag(y * cols + x);
                    bit <<= 1;
                });
                bool applied = game.chord(cell);
                assert_(applied, "双击回放失败");
            } else {
                game.unflag(cell);
                game.play(cell % cols, cell / cols);
            }
        }
        int state;
        assert_(std::scanf("%d", &state) == 1 && state == (int)game.state(), "终局状态变化");
        ++games;
        won += game.state() == Game::State::Won;
        lost += game.state() == Game::State::Lost;
        std::fflush(stdout);
    }
    std::fprintf(stderr, "games=%d won=%d lost=%d seconds=%.3f/%d\n", games, won, lost, counters.elapsed(start) / 1e9, seconds);
}
#endif
