#include "algo/thrp_engine/bruteforce/strategy.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>
#include <type_traits>

#include "algo/thrp_engine/bruteforce/ceff.h"
#include "algo/thrp_engine/bruteforce/click_query.h"
#include "algo/thrp_engine/move_proof/move_proof.h"
#include "algo/thrp_engine/bruteforce/moves.h"
#include "core/assert.h"
#include "core/compiler.h"

namespace mss {

template <int Words>
void ThrPStrategy<Words>::solve(const ThrPGeometry<Words> &geometry, const vector<ThrPLayout<Words>> &layouts,
                                const ThrPView<Words> &root, int spent, const ThrPMove &fixed, const ThrPScoring::Config &scoring,
                                std::size_t queryLimit, Result &result, ThrPObserver<std::size_t> progress, span<const int> requested) {
    if (scoring.mode == ThrPScoring::Config::Mode::GoalEff)
        return Solver<ThrPScoring::Score>().solve(geometry, layouts, root, spent, fixed, scoring, queryLimit, result, progress, requested);
    Solver<long double>().solve(geometry, layouts, root, spent, fixed, scoring, queryLimit, result, progress, requested);
}

ThrPScoring::Score ThrPScoring::score(Zne zne, const ThrPBoard &board, const Config &config) {
    const int total = zne.clicks, scaled = 100 * zne.threeBV;
    if (total == 0 || scaled < (long long)config.minThrPPercent * total) return {};
    if (config.mode != Config::Mode::Ceff)
        return {config.mode == Config::Mode::GoalEff, std::exp2(20.0L * (zne.threeBV - total) / total)};

    const span<const Ceff::Point> table = Ceff().table(board.rows, board.cols, board.mines);
    if (scaled < table[0].percent * total) return {};
    // 超过最高档时继续使用最后一段的增长倍率。
    const int last = table.size - 1;
    int upper = 1;
    while (upper < last && scaled > table[upper].percent * total) ++upper;
    const Ceff::Point &a = table[upper - 1], &b = table[upper];
    if (scaled == b.percent * total) return {0, b.score};
    const long double fraction = (long double)(scaled - a.percent * total) / ((b.percent - a.percent) * total);
    return {0, a.score * std::pow(b.score / a.score, fraction)};
}

template <int Words>
template <typename Score>
struct ThrPStrategy<Words>::Solver {
    void solve(const ThrPGeometry<Words> &geometry, const vector<ThrPLayout<Words>> &layouts,
               const ThrPView<Words> &root, int spent, const ThrPMove &fixed, const ThrPScoring::Config &scoring,
               std::size_t queryLimit, Result &result, ThrPObserver<std::size_t> progress, span<const int> requested) {
        const int cells = geometry.board.cells, safe = cells - geometry.board.mines;
        result.evaluations.size = result.distributions.data.size = result.winsByExtraClicks.data.size = 0;
        result.queries = 0;
        result.exhausted = false;
        if (!layouts.size) {
            if (!requested.size && fixed.kind != ThrPMove::Kind::None) result.evaluations.push_back({fixed});
            return;
        }

        Workspace &workspace = getWorkspace();
        vector<ThrPStrategyBoard<Words>> &boards = workspace.prepared.boards;
        vector<Candidate> &initial = workspace.initial;
        vector<int> &rank = workspace.prepared.rank;
        vectorPool<Win> &traces = workspace.traces;
        FlatHashTable<Key, Cached, Hash> &exact = workspace.exact;
        vector<Win> &completedWins = workspace.completedWins;
        typename ThrPClickQuery<Words>::Cache &distances = workspace.distances;
        Rewards &rewards = workspace.prepared.rewards;
        boards.resize(layouts.size);
        initial.resize(layouts.size);
        rank.resize(layouts.size);
        const ThrPCells<Words> *adjacent = geometry.adjacent;
        bool used[Words * 64 + 1]{};
        for (int i = 0; i < (int)layouts.size; ++i) {
            ThrPStrategyBoard<Words> &board = boards[i];
            board.mines = layouts[i].mines;
            board.zeros = {};
            for (int cell = 0; cell < cells; ++cell) {
                const int digit = board.mines.test(cell) ? 9 : (board.mines & adjacent[cell]).popcount();
                board.digits[cell] = digit;
                if (digit == 0) board.zeros.set(cell);
            }
            initial[i] = {i, spent + layouts[i].remaining};
            used[layouts[i].threeBV] = true;
            if ((i & 4095) == 0) progress(0);
        }
        vector<std::uint32_t> &conflicts = workspace.prepared.conflicts;
        vector<ThrPCells<Words>> &regions = workspace.prepared.regions;
        conflicts.size = 0;
        regions.size = 0;
        if (layouts.size > 1 && layouts.size <= 32) {
            conflicts.resize(layouts.size);
            std::fill_n(conflicts.data, conflicts.size, 0);
            bool anyConflict = false;
            for (int a = 0; a < (int)layouts.size; ++a) {
                for (int b = a + 1; b < (int)layouts.size; ++b) {
                    int cell = 0;
                    for (; cell < cells; ++cell) {
                        const int x = boards[a].digits[cell], y = boards[b].digits[cell];
                        if (x != 9 && y != 9 && x != y) break;
                    }
                    if (cell != cells) continue;
                    // 两张图的共同安全格全同，第一次能分辨它们的点击必定炸掉其中一张。
                    conflicts[a] |= std::uint32_t{1} << b;
                    conflicts[b] |= std::uint32_t{1} << a;
                    anyConflict = true;
                }
            }
            if (!anyConflict) conflicts.size = 0;
            findRegions(geometry, boards, root, regions);
        }
        rewards.limits[safe] = 100 * safe / scoring.minThrPPercent;
        int entries = 0;
        for (int bv = 0; bv <= safe; ++bv) {
            if (!used[bv]) continue;
            rewards.offsets[bv] = entries;
            rewards.limits[bv] = 100 * bv / scoring.minThrPPercent;
            entries += rewards.limits[bv] + 1;
        }
        rewards.values.resize(entries);
        ThrPScoring scorer;
        for (int bv = 0; bv <= safe; ++bv) {
            if (!used[bv]) continue;
            Score *scores = rewards.values.data + rewards.offsets[bv];
            for (int t = 0; t <= rewards.limits[bv]; ++t) {
                const ThrPScoring::Score value = scorer.score({bv, t}, geometry.board, scoring);
                if constexpr (!std::is_floating_point_v<Score>) scores[t] = value;
                else scores[t] = value.points;
            }
        }

        auto betterRatio = [&](Candidate a, Candidate b) {
            const int left = layouts[a.id].threeBV * b.clickLowerBound, right = layouts[b.id].threeBV * a.clickLowerBound;
            return left != right ? left > right : a.id < b.id;
        };
        std::sort(initial.data, initial.data + initial.size, betterRatio);
        for (std::size_t i = 0; i < initial.size; ++i) rank[initial[i].id] = i;
        distances.clear(boards, {regions.data, (int)regions.size});
        exact.clear();
        traces.data.size = 0;

        // 各根招沿用同一批摆法、DOM 查询缓存和精确子策略，根部下界各自累计。
        const span<const Candidate> all{initial.data, (int)initial.size};
        auto solveRoot = [&](Result::Evaluation &entry) {
            constexpr long double eps = std::numeric_limits<long double>::epsilon();
            Expansion expansion(queryLimit, progress);
            const Root start(root, spent, entry.move);
            completedWins.size = 0;

            const std::size_t count = initial.size;
            for (;;) {
                const std::size_t before = distances.queries();
                expansion.query.progress(before);
                Score upper{};
                for (int i = 0; i < (int)expansion.prefix; ++i) upper += rewards.at(layouts[initial[i].id].threeBV, initial[i].clickLowerBound);
                // 达标摆法数是整数，只给浮点分数留舍入余量。
                if constexpr (!std::is_floating_point_v<Score>) expansion.slack = {0, upper.points * expansion.prefix * 64 * eps};
                else expansion.slack = upper * expansion.prefix * 64 * eps;
                // 扩批后，同一局面、旗位、候选集合和已用点击数的精确策略仍然有效。
                const Answer answer = search(geometry, layouts, workspace.prepared, distances, exact, traces, start, expansion,
                                             {start.view, start.spent, {initial.data, (int)expansion.prefix}, 0, {}});
                if (expansion.query.interrupted) break;
                expansion.previousMove = answer.move;
                expansion.previousScore = answer.score;
                entry.reachedUpperBound = answer.reachedUpper;
                completedWins.resize(answer.wins.size);
                if (answer.wins.size) std::copy_n(answer.wins.data, answer.wins.size, completedWins.data);
                entry.completed = expansion.prefix;
                if (expansion.prefix == count) break;
                std::size_t next = std::min(count, expansion.prefix * 2);
                const std::size_t queried = distances.queries();
                if (expansion.previousPrefix && next < count && queried > before) {
                    // 查询额度与新增摆法数的乘积可能超过 Wasm 的 32 位 size_t。
                    const unsigned long long remaining = expansion.query.limit - queried;
                    const unsigned long long capacity = remaining * (expansion.prefix - expansion.previousPrefix) / (queried - before);
                    if (capacity < next - expansion.prefix) {
                        const std::size_t minimum = (expansion.prefix + 4) / 5;
                        const std::size_t estimated = capacity / 2;
                        next = expansion.prefix + std::max(minimum, estimated);
                    }
                }
                expansion.previousPrefix = expansion.prefix;
                expansion.prefix = next;
            }
            result.exhausted |= expansion.query.interrupted;
            if constexpr (std::is_floating_point_v<Score>) entry.scoreSum = expansion.previousScore;
            else entry.scoreSum = expansion.previousScore.points;
            entry.won = completedWins.size;
            entry.reachedUpperBound &= !expansion.query.interrupted;
            result.queries = distances.queries();
            expansion.query.progress(result.queries);
            entry.distribution = summarize(layouts, all, {completedWins.data, (int)completedWins.size}, entry.completed,
                                           result.distributions, result.winsByExtraClicks);
            if (start.fixed.kind == ThrPMove::Kind::None) entry.move = expansion.previousMove;
        };
        if (!requested.size) {
            result.evaluations.push_back({fixed});
            solveRoot(result.evaluations[0]);
            return;
        }

        ThrPCells<Words> targets;
        for (int cell : requested) targets.set(cell);
        vector<int> &ids = workspace.frames[0].ids;
        ids.resize(layouts.size);
        std::iota(ids.data, ids.data + ids.size, 0);
        vector<ThrPMove> &moves = workspace.rootMoves;
        ThrPMoves<Words>().moves(geometry, root, boards, {ids.data, (int)ids.size}, true, moves);
        vectorPool<Result::Ratio>::vector unsearched{};
        for (int i = 0; i < (int)moves.size; ++i) {
            const ThrPMove &move = moves[i];
            if (!targets.test(move.cell)) continue;
            result.evaluations.push_back({move});
            Result::Evaluation &entry = result.evaluations[result.evaluations.size - 1];
            if (!result.exhausted) solveRoot(entry);
            else {
                // 预算用尽后仍保留剩余招法，共用尚未搜索的摆法分布。
                if (!unsearched.count)
                    unsearched = summarize(layouts, all, {}, 0, result.distributions, result.winsByExtraClicks);
                entry.distribution = unsearched;
            }
        }
        if (result.evaluations.size > 1)
            std::stable_sort(result.evaluations.data, result.evaluations.data + result.evaluations.size, [&](const Result::Evaluation &a, const Result::Evaluation &b) {
                const bool aComplete = a.completed == layouts.size, bComplete = b.completed == layouts.size;
                if (aComplete != bComplete) return aComplete;
                if (!aComplete) return false;
                if (scoring.mode == ThrPScoring::Config::Mode::GoalEff && a.won != b.won) return a.won > b.won;
                return a.scoreSum > b.scoreSum;
            });
    }

  private:
    struct Candidate {
        int id;
        std::uint16_t clickLowerBound; // 累计点击数下界，根部和已求出最少点击数的候选取精确值。
        std::int16_t exactAfterMove; // 仅在候选动作尚待查询时使用，-1 表示尚无精确结论。

        Candidate(int id, int clickLowerBound, int exact = -1) : id(id), clickLowerBound(clickLowerBound), exactAfterMove(exact) {}
    };

    struct Win {
        int id;
        int clicks;
    };

    struct Answer {
        ThrPMove move;
        Score score;
        span<const Win> wins; // 借用当前帧或精确缓存；调用方在下次递归或缓存扩容前读取。
        bool exact;
        bool reachedUpper;
    };

    struct Cached {
        Score score;
        vectorPool<Win>::vector wins;

        Answer read(const vectorPool<Win> &traces) const {
            return {{}, score, {wins.count ? traces.data.data + wins.offset : nullptr, (int)wins.count}, true, false};
        }
    };

    struct Key {
        ThrPView<Words> view;
        U128 ids;
        int spent;
        bool operator==(const Key &) const = default;
    };

    struct Hash {
        std::size_t operator()(const Key &key) const {
            const U128 hash = key.view.hash();
            return splitmix64(hash.lo ^ key.ids.lo ^ splitmix64(hash.hi ^ key.ids.hi ^ key.spent));
        }
    };

    struct Rewards {
        // 危险：solve 只填实际出现的 3BV 行，评分按雷图的 3BV 读取。另为全盘安全格数写入点击上限。
        int offsets[Words * 64 + 1];
        int limits[Words * 64 + 1];
        vector<Score> values;

        Score at(int threeBV, int total) const {
            return total <= limits[threeBV] ? values[offsets[threeBV] + total] : Score{};
        }
    };

    // 同一批雷图的预计算结果；boards 和 rank 均按 solve 输入的雷图编号访问。
    struct Prepared {
        vector<ThrPStrategyBoard<Words>> boards;
        vector<std::uint32_t> conflicts;
        vector<ThrPCells<Words>> regions;
        vector<int> rank;
        Rewards rewards;
    };

    struct Root {
        ThrPView<Words> view;
        int spent;
        ThrPMove fixed;

        Root(const ThrPView<Words> &view, int spent, const ThrPMove &fixed) : view(view), spent(spent), fixed(fixed) {}
    };

    struct Expansion {
        struct Query {
            std::size_t limit;
            ThrPObserver<std::size_t> progress;
            bool interrupted;

            Query(std::size_t limit, ThrPObserver<std::size_t> progress) : limit(limit), progress(progress), interrupted(false) {}
        } query;

        std::size_t prefix;
        std::size_t previousPrefix;
        ThrPMove previousMove;
        Score previousScore;
        Score slack;

        Expansion(std::size_t limit, ThrPObserver<std::size_t> progress)
            : query(limit, progress), prefix(1), previousPrefix(0), previousScore(), slack() {}
    };

    struct Node {
        ThrPView<Words> view;
        int paid;
        // 借用根候选或父递归帧的候选切片，只在当前递归调用链有效。
        span<const Candidate> possible;
        int depth;
        Score need;

        Node(const ThrPView<Words> &view, int paid, span<const Candidate> possible, int depth, Score need)
            : view(view), paid(paid), possible(possible), depth(depth), need(need) {}
    };

    struct Workspace {
        struct Branch {
            ThrPCells<Words> revealed;
            vectorPool<Candidate>::vector possible;
            Score upper;
            Score single;
            Score guaranteed;
            vectorPool<Win>::vector cachedWins;
            bool cached;
        };

        struct Pending {
            std::size_t candidate;
            std::size_t branch;
        };

        struct Action {
            struct Bounds {
                Score upper;
                Score singleEstimate;
                Score largestBranch;
                Score guaranteed;
                int possibleWins;

                Bounds() : upper(), singleEstimate(), largestBranch(), guaranteed(), possibleWins(0) {}
            } score;

            struct Query {
                vectorPool<Pending>::vector pending;
                std::size_t completed;
                bool precise;

                Query(vectorPool<Pending>::vector pending) : pending(pending), completed(0), precise(false) {}
            } query;

            ThrPMove move;
            ThrPCells<Words> flags;
            vectorPool<Branch>::vector branches;
            int spent;

            Action(const ThrPMove &move, const ThrPCells<Words> &flags, vectorPool<Branch>::vector branches, int spent,
                   vectorPool<Pending>::vector pending)
                : query(pending), move(move), flags(flags), branches(branches), spent(spent) {}
        };

        struct Frame {
            typename ThrPMoves<Words>::Result trial;
            vector<int> ids, heap, branchOrder;
            vector<ThrPMove> moves;
            vector<Action> actions;
            vectorPool<Pending> pending;
            vector<typename ThrPClickQuery<Words>::Estimate> estimates;
            vectorPool<Branch> branches;
            vectorPool<Candidate> candidates;
            vector<Win> trialWins, bestWins;
        };

        Prepared prepared;
        vector<Candidate> initial;
        vector<ThrPMove> rootMoves;
        vector<int> position, wonAt;
        vector<ThrPCells<Words>> regionLinks;
        vectorPool<Win> traces;
        FlatHashTable<Key, Cached, Hash> exact;
        vector<Win> completedWins;
        typename ThrPClickQuery<Words>::Cache distances;
        // 每步揭开新格或拔去开局已有的旗。成功双击新插的旗在各剩余雷图中都是雷，搜索不会再拔。
        Frame frames[2 * Words * 64 + 1];
    };

    MSS_NOINLINE Workspace &getWorkspace() {
        static thread_local Workspace workspace;
        return workspace;
    }

    Score compatibleUpper(span<const Candidate> possible, const vector<ThrPLayout<Words>> &layouts,
                          const Rewards &rewards, const vector<std::uint32_t> &conflicts) {
        std::uint32_t remaining = 0;
        Score byId[32], upper{};
        for (Candidate entry : possible) {
            remaining |= std::uint32_t{1} << entry.id;
            byId[entry.id] = rewards.at(layouts[entry.id].threeBV, entry.clickLowerBound);
            upper += byId[entry.id];
        }
        // 每张图至多参加一次扣减；互斥两张图的满分最多拿其中较高的一个。
        while (remaining) {
            const int a = std::countr_zero(remaining);
            remaining &= remaining - 1;
            const std::uint32_t rivals = conflicts[a] & remaining;
            if (!rivals) continue;
            const int b = std::countr_zero(rivals);
            remaining &= ~(std::uint32_t{1} << b);
            upper -= std::min(byId[a], byId[b]);
        }
        return upper;
    }

    typename vectorPool<Win>::vector store(vectorPool<Win> &traces, const vector<Win> &wins) {
        const typename vectorPool<Win>::vector result{traces.data.size, wins.size};
        traces.data.resize(result.offset + result.count);
        if (wins.size) std::memcpy(traces.data.data + result.offset, wins.data, wins.size * sizeof(Win));
        return result;
    }

    void findRegions(const ThrPGeometry<Words> &geometry, const vector<ThrPStrategyBoard<Words>> &boards,
                     const ThrPView<Words> &root, vector<ThrPCells<Words>> &regions) {
        const int cells = geometry.board.cells;
        const ThrPCells<Words> *adjacent = geometry.adjacent;
        ThrPCells<Words> allMines(cells), anyMines, zeros;
        for (std::size_t i = 0; i < boards.size; ++i) {
            const ThrPStrategyBoard<Words> &board = boards[i];
            allMines &= board.mines;
            anyMines |= board.mines;
            zeros |= board.zeros;
        }
        const ThrPCells<Words> variable = anyMines & ~allMines;
        const ThrPCells<Words> covered = ThrPCells<Words>(cells) & ~root.revealed;
        Workspace &workspace = getWorkspace();
        vector<ThrPCells<Words>> &links = workspace.regionLinks;
        links.resize(cells);
        std::fill_n(links.data, cells, ThrPCells<Words>{});
        auto join = [&](const ThrPCells<Words> &group) { group.forEachSetBit([&](int cell) { links[cell] |= group; }); };
        auto includeCenter = [&](int cell, ThrPCells<Words> group) {
            if (covered.test(cell)) group.set(cell);
            join(group);
        };
        // 雷位会改变相邻格的数字，零会继续翻开相邻格。
        ((variable | zeros) & covered).forEachSetBit([&](int cell) { includeCenter(cell, adjacent[cell] & covered); });
        for (int cell = 0; cell < cells; ++cell) {
            const ThrPCells<Words> nearby = adjacent[cell] & covered;
            if (nearby.popcount() < 2) continue;
            for (std::size_t i = 0; i < boards.size; ++i) {
                const ThrPStrategyBoard<Words> &board = boards[i];
                const int digit = board.digits[cell];
                if (digit == 0 || digit == 9 || (nearby & ~board.mines).popcount() < 2) continue;
                // 只开一格的双击可以改用单开，需共用旗的多格双击必须留在同一区域。
                includeCenter(cell, nearby);
                break;
            }
        }
        ThrPCells<Words> pending = covered;
        while ((pending & ~allMines).any()) {
            ThrPCells<Words> region, frontier;
            frontier.set((pending & ~allMines).firstSetBit());
            do {
                region |= frontier;
                pending &= ~frontier;
                ThrPCells<Words> reached;
                frontier.forEachSetBit([&](int cell) { reached |= links[cell]; });
                frontier = reached & pending;
            } while (frontier.any());
            regions.push_back(region);
        }
    }

    bool provePair(const ThrPGeometry<Words> &geometry, const vector<ThrPStrategyBoard<Words>> &boards,
                   typename ThrPClickQuery<Words>::Cache &distances, const ThrPView<Words> &start, int startSpent,
                   Candidate a, Candidate b) {
        const int cells = geometry.board.cells, safe = cells - geometry.board.mines;
        const ThrPCells<Words> *adjacent = geometry.adjacent;
        ThrPClickQuery<Words> query;
        if (!distances.canEstimate(a.id) || !distances.canEstimate(b.id)) return false;
        const ThrPStrategyBoard<Words> &boardA = boards[a.id], &boardB = boards[b.id];
        const ThrPCells<Words> commonSafe = ThrPCells<Words>(cells) & ~(boardA.mines | boardB.mines);
        ThrPView<Words> view = start;
        int paid = startSpent;
        while (paid < std::min(a.clickLowerBound, b.clickLowerBound)) {
            const ThrPCells<Words> hidden = commonSafe & ~view.revealed;
            const int remainingA = a.clickLowerBound - paid, remainingB = b.clickLowerBound - paid;
            typename ThrPClickQuery<Words>::Estimate choiceA, choiceB;
            query.estimate(geometry, distances, a.id, boardA, view, remainingA, false, choiceA);
            query.estimate(geometry, distances, b.id, boardB, view, remainingB, false, choiceB);
            ThrPView<Words> next;
            int nextPaid = 0, largest = 0;
            const ThrPCells<Words> opens = choiceA.opens() & choiceB.opens() & hidden & ~view.flags;
            ThrPCells<Words> candidates = opens | (choiceA.chords() & choiceB.chords() & view.revealed);
            while (candidates.any()) {
                const int cell = candidates.firstSetBit();
                candidates.reset(cell);
                ThrPMove move;
                if (hidden.test(cell)) {
                    move = {ThrPMove::Kind::Open, cell};
                } else {
                    if (!boardA.digits[cell] || (adjacent[cell] & hidden).popcount() < 2) continue;
                    const ThrPCells<Words> mines = adjacent[cell] & boardA.mines;
                    if (mines != (adjacent[cell] & boardB.mines)) continue;
                    const std::uint8_t added = geometry.neighborFlags(cell, mines & ~view.flags);
                    const std::uint8_t removed = geometry.neighborFlags(cell, view.flags & ~mines);
                    move = {ThrPMove::Kind::Chord, cell, added, removed};
                }
                const int total = paid + ThrPMoves<Words>().clicks(move);
                if (total > a.clickLowerBound || total > b.clickLowerBound) continue;
                ThrPView<Words> afterA, afterB;
                if (!ThrPMoves<Words>().play(geometry, move, view, boardA, afterA) || !ThrPMoves<Words>().play(geometry, move, view, boardB, afterB)) continue;
                const ThrPCells<Words> opened = afterA.revealed & ~view.revealed;
                bool different = afterA.revealed != afterB.revealed;
                opened.forEachSetBit([&](int cell) { different |= boardA.digits[cell] != boardB.digits[cell]; });
                if (different) return true;
                const int count = opened.popcount();
                if (count > largest) {
                    largest = count;
                    next = afterA;
                    nextPaid = total;
                }
            }
            if (!largest) return false;
            view = next;
            paid = nextPaid;
        }
        return view.revealed.popcount() == safe;
    }

    Answer search(const ThrPGeometry<Words> &geometry, const vector<ThrPLayout<Words>> &layouts, const Prepared &prepared,
                  typename ThrPClickQuery<Words>::Cache &distances, FlatHashTable<Key, Cached, Hash> &exact,
                  vectorPool<Win> &traces, const Root &root, Expansion &expansion, const Node &node) {
        using Action = Workspace::Action;
        using Branch = Workspace::Branch;
        using Pending = Workspace::Pending;
        const int cells = geometry.board.cells, safe = cells - geometry.board.mines;
        constexpr long double eps = std::numeric_limits<long double>::epsilon();
        Workspace &workspace = getWorkspace();
        vector<int> &position = workspace.position;
        position.resize(layouts.size);
        const vector<ThrPStrategyBoard<Words>> &boards = prepared.boards;
        const vector<std::uint32_t> &conflicts = prepared.conflicts;
        const vector<int> &rank = prepared.rank;
        const Rewards &rewards = prepared.rewards;
        ThrPClickQuery<Words> query;
        auto score = [&](int id, int total) { return rewards.at(layouts[id].threeBV, total); };
        auto sameScore = [&](Score a, Score b) {
            if constexpr (!std::is_floating_point_v<Score>) return a.goals == b.goals && std::abs(a.points - b.points) <= expansion.slack.points;
            else return std::abs(a - b) <= expansion.slack;
        };
        auto improves = [&](Score a, std::size_t aw, Score b, std::size_t bw) {
            if constexpr (!std::is_floating_point_v<Score>) {
                if (a.goals != b.goals) return a.goals > b.goals;
                return a.points > b.points + 32 * eps * std::max(aw, bw) * std::max(a.points, b.points);
            } else {
                if (a == (long double)aw && b == (long double)bw) return aw > bw;
                return a > b + 32 * eps * std::max(aw, bw) * std::max(a, b);
            }
        };

        const bool atRoot = node.depth == 0;
        typename Workspace::Frame &frame = workspace.frames[node.depth];
        vector<Win> &trialWins = frame.trialWins, &bestWins = frame.bestWins;
        const Answer none{{}, {}, {}, true, false};
        if (!node.possible.size) return none;
        if (node.view.revealed.popcount() == safe || (!atRoot && node.possible.size == 1)) {
            bestWins.size = 0;
            Score upper{};
            for (Candidate entry : node.possible) {
                bestWins.push_back({entry.id, entry.clickLowerBound});
                upper += score(entry.id, entry.clickLowerBound);
            }
            return {{}, upper, {bestWins.data, (int)bestWins.size}, true, true};
        }

        Score nodeUpper{}, extraUpper{}, bestSingle{};
        U128Hasher identities;
        int old = 0;
        for (Candidate entry : node.possible) {
            const Score upper = score(entry.id, entry.clickLowerBound);
            nodeUpper += upper;
            bestSingle = std::max(bestSingle, upper);
            if (rank[entry.id] < (int)expansion.previousPrefix) ++old;
            else extraUpper += upper;
        }
        // 固定根招可能踩雷或多花点击，逐盘最优分只在可自由选招时才是下界。
        Score guarantee = atRoot ? expansion.previousScore : Score{};
        if (!atRoot || root.fixed.kind == ThrPMove::Kind::None) guarantee = std::max(guarantee, bestSingle);
        if (conflicts.size && node.possible.size > 1) nodeUpper = compatibleUpper(node.possible, layouts, rewards, conflicts);
        // group 和后续筛选都保持组内输入顺序，上一批的候选恰好是当前组的前 old 项。
        for (int i = 0; i < old; ++i) identities.mix(node.possible[i].id);
        const Key older{node.view, identities.finalize(), node.paid};
        for (int i = old; i < node.possible.size; ++i) identities.mix(node.possible[i].id);
        const Key key{node.view, identities.finalize(), node.paid};
        if (!atRoot) {
            if (const Cached *cached = exact.find(key)) return cached->read(traces);
            if (old && old != node.possible.size)
                if (const Cached *cached = exact.find(older)) {
                    nodeUpper = std::min(nodeUpper, cached->score + extraUpper);
                    guarantee = std::max(guarantee, cached->score);
                }
            if (nodeUpper + expansion.slack < node.need) return {{}, nodeUpper, {}, false, false};
            if (conflicts.size && node.possible.size == 2) {
                const Candidate a = node.possible[0], b = node.possible[1];
                if (conflicts[a.id] & (std::uint32_t{1} << b.id)) {
                    const Score aScore = score(a.id, a.clickLowerBound), bScore = score(b.id, b.clickLowerBound);
                    const Candidate best = aScore >= bScore ? a : b;
                    bestWins.size = 0;
                    bestWins.push_back({best.id, best.clickLowerBound});
                    const Score achieved = std::max(aScore, bScore);
                    exact.emplace(key, {achieved, store(traces, bestWins)});
                    return {{}, achieved, {bestWins.data, (int)bestWins.size}, true, true};
                }
            }
            if (node.possible.size == 2 && provePair(geometry, boards, distances, node.view, node.paid, node.possible[0], node.possible[1])) {
                bestWins.size = 0;
                for (Candidate entry : node.possible) bestWins.push_back({entry.id, entry.clickLowerBound});
                exact.emplace(key, {nodeUpper, store(traces, bestWins)});
                return {{}, nodeUpper, {bestWins.data, (int)bestWins.size}, true, true};
            }
        }

        ThrPMove forced = atRoot ? root.fixed : ThrPMove{};
        ThrPCells<Words> decisions;
        if (!atRoot) {
            typename ThrPMoveProof<Words>::Facts facts{ThrPCells<Words>(cells), ThrPCells<Words>(cells), {}};
            for (Candidate entry : node.possible) {
                facts.mines &= boards[entry.id].mines;
                facts.safe &= ~boards[entry.id].mines;
                facts.possibleZeros |= boards[entry.id].zeros;
            }
            forced = ThrPMoveProof<Words>().prove(geometry, node.view, boards[node.possible[0].id].digits, facts);
            if (forced.kind == ThrPMove::Kind::None) {
                const ThrPCells<Words> variable = ThrPCells<Words>(cells) & ~(facts.mines | facts.safe);
                for (std::size_t i = 0; i < prepared.regions.size; ++i)
                    if ((prepared.regions[i] & variable).any()) decisions |= prepared.regions[i];
            }
        }
        const bool proved = forced.kind != ThrPMove::Kind::None && !atRoot;
        vector<ThrPMove> &moves = frame.moves;
        vector<int> &ids = frame.ids;
        ids.resize(node.possible.size);
        for (int i = 0; i < node.possible.size; ++i) {
            ids[i] = node.possible[i].id;
            position[ids[i]] = i;
        }
        moves.size = 0;
        if (forced.kind != ThrPMove::Kind::None) moves.push_back(forced);
        else ThrPMoves<Words>().moves(geometry, node.view, boards, {ids.data, (int)ids.size}, atRoot, moves);
        if (decisions.any()) {
            // 独立区域的雷位已知时，可以留到分清雷图后按最少余击完成。
            const ThrPCells<Words> *adjacent = geometry.adjacent;
            const ThrPCells<Words> hidden = decisions & ~node.view.revealed;
            std::size_t kept = 0;
            for (std::size_t i = 0; i < moves.size; ++i) {
                const ThrPMove move = moves[i];
                const bool chord = move.kind == ThrPMove::Kind::Chord || move.kind == ThrPMove::Kind::OpenAndChord;
                const bool relevant = decisions.test(move.cell) || (chord && (adjacent[move.cell] & hidden).any());
                if (relevant) moves[kept++] = move;
            }
            if (kept) moves.size = kept;
        }
        vector<typename ThrPClickQuery<Words>::Estimate> &estimates = frame.estimates;
        if (!proved) {
            estimates.resize(node.possible.size);
            for (int i = 0; i < node.possible.size; ++i) {
                const Candidate entry = node.possible[i];
                // 根最优方案的下界最多比根最少总点击多一击。
                const bool skipRootOptimum = entry.clickLowerBound > root.spent + layouts[entry.id].remaining;
                query.estimate(geometry, distances, entry.id, boards[entry.id], node.view, entry.clickLowerBound - node.paid, skipRootOptimum, estimates[i]);
            }
        }

        vector<Action> &actions = frame.actions;
        vector<int> &heap = frame.heap;
        vectorPool<Branch> &branches = frame.branches;
        vectorPool<Candidate> &candidates = frame.candidates;
        vectorPool<Pending> &pending = frame.pending;
        actions.size = heap.size = branches.data.size = candidates.data.size = pending.data.size = 0;
        bestWins.size = 0;
        for (std::size_t i = 0; i < moves.size; ++i) {
            const ThrPMove &move = moves[i];
            const int total = node.paid + ThrPMoves<Words>().clicks(move);
            if (total > rewards.limits[safe]) continue;
            typename ThrPMoves<Words>::Result &trial = frame.trial;
            const int targets = ThrPMoves<Words>().group(geometry, move, node.view, boards, {ids.data, (int)ids.size}, trial);
            // 点击方案表只记录直接揭开至少两个邻格的双击。
            const bool useEstimate = !proved && (move.kind == ThrPMove::Kind::Open || move.kind == ThrPMove::Kind::Unflag || targets - (move.kind == ThrPMove::Kind::OpenAndChord) >= 2);
            Action action(move, trial.flags, branches.push_back(), total, pending.push_back());
            for (std::size_t g = 0; g < trial.groups.size; ++g) {
                const typename ThrPMoves<Words>::Group &group = trial.groups[g];
                Branch branch{group.revealed, candidates.push_back(), {}, {}, {}, {}, false};
                const int minFinal = total + (group.revealed.popcount() != safe);
                U128Hasher branchIds;
                for (int id : trial.layouts.span(group.layouts)) {
                    const int index = position[id];
                    const int lowerBound = node.possible[index].clickLowerBound;
                    int minimum = std::max(lowerBound, minFinal);
                    int known = -1;
                    if (useEstimate) {
                        const typename ThrPClickQuery<Words>::Bound bound = query.bound(estimates[index], move,
                                                                      lowerBound - node.paid, root.spent + layouts[id].remaining - node.paid);
                        minimum = std::max(minimum, node.paid + bound.clicks);
                        if (bound.exact) known = minimum - total;
                    }
                    const Score upper = score(id, minimum);
                    if (upper == Score{}) continue;
                    candidates.push_back(branch.possible, {id, minimum, known});
                    branchIds.mix(id);
                    branch.upper += upper;
                    branch.single = std::max(branch.single, upper);
                }
                if (!branch.possible.count) continue;
                if (conflicts.size && branch.possible.count > 1)
                    branch.upper = compatibleUpper({candidates.data.data + branch.possible.offset, (int)branch.possible.count}, layouts, rewards, conflicts);
                const Cached *known = exact.find({{group.revealed, trial.flags}, branchIds.finalize(), total});
                if (known) {
                    branch.cached = true;
                    branch.cachedWins = known->wins;
                    branch.upper = branch.single = branch.guaranteed = known->score;
                } else if (group.revealed.popcount() == safe) branch.guaranteed = branch.single = branch.upper;
                else if (proved) branch.guaranteed = branch.single;
                else
                    for (std::size_t i = branch.possible.offset; i < branch.possible.offset + branch.possible.count; ++i)
                        pending.push_back(action.query.pending, {i, branches.data.size});
                action.score.guaranteed += branch.guaranteed;
                branches.push_back(action.branches, branch);
                action.score.upper += branch.upper;
                action.score.singleEstimate += branch.single;
                action.score.largestBranch = std::max(action.score.largestBranch, branch.upper);
                action.score.possibleWins += branch.possible.count;
            }
            if (!action.score.possibleWins) continue;
            guarantee = std::max(guarantee, action.score.guaranteed);
            action.query.precise = action.query.pending.count == 0;
            if (!action.query.precise) {
                Pending *first = pending.data.data + action.query.pending.offset;
                std::sort(first, first + action.query.pending.count, [&](const Pending &a, const Pending &b) {
                    const Candidate x = candidates.data[a.candidate], y = candidates.data[b.candidate];
                    const int difference = layouts[x.id].threeBV * y.clickLowerBound - layouts[y.id].threeBV * x.clickLowerBound;
                    if (difference) return difference > 0;
                    return a.branch != b.branch ? a.branch < b.branch : x.id < y.id;
                });
            }
            heap.push_back(actions.size);
            actions.push_back(action);
        }

        auto worse = [&](int a, int b) {
            const Action &x = actions[a], &y = actions[b];
            if (x.score.upper != y.score.upper) return x.score.upper < y.score.upper;
            const bool xPreferred = atRoot && x.move == expansion.previousMove, yPreferred = atRoot && y.move == expansion.previousMove;
            if (xPreferred != yPreferred) return yPreferred;
            if (x.query.precise != y.query.precise) return y.query.precise;
            if (x.score.singleEstimate != y.score.singleEstimate) return x.score.singleEstimate < y.score.singleEstimate;
            if (x.score.largestBranch != y.score.largestBranch) return x.score.largestBranch > y.score.largestBranch;
            return a > b;
        };
        if (heap.size) std::make_heap(heap.data, heap.data + heap.size, worse);
        Score best{};
        ThrPMove bestMove;
        auto canImprove = [&](int index) {
            const Action &action = actions[index];
            return !bestWins.size || improves(action.score.upper, action.score.possibleWins, best, bestWins.size);
        };
        bool anySkipped = false;
        while (heap.size) {
            const int index = heap[0];
            Action &action = actions[index];
            if (action.score.upper + expansion.slack < std::max({best, node.need, guarantee})) {
                anySkipped |= action.score.upper + expansion.slack < node.need;
                break;
            }
            std::pop_heap(heap.data, heap.data + heap.size, worse);
            --heap.size;
            if (!canImprove(index)) continue;

            if (!action.query.precise) {
                const Pending item = pending.data[action.query.pending.offset + action.query.completed++];
                Candidate &entry = candidates.data[item.candidate];
                Branch &branch = branches.data[item.branch];
                const ThrPView<Words> state{branch.revealed, action.flags};
                const ThrPLayout<Words> &layout = layouts[entry.id];
                const int limit = rewards.limits[layout.threeBV];
                const int budget = limit - action.spent;
                const std::size_t before = distances.queries();
                const int remaining = query.minimum(geometry, distances, entry.id, boards[entry.id], {state, budget, entry.exactAfterMove, expansion.query.limit},
                                                     {root.view, layout.remaining, limit - root.spent, {prepared.regions.data, (int)prepared.regions.size}});
                if (remaining == ThrPClickQuery<Words>::limitReached) {
                    expansion.query.interrupted = true;
                    return none;
                }
                if (distances.queries() != before && !(distances.queries() & 255)) expansion.query.progress(distances.queries());
                const int final = remaining < 0 ? limit + 1 : action.spent + remaining;
                const Score bound = score(entry.id, final);
                Score difference = bound - score(entry.id, entry.clickLowerBound);
                entry.clickLowerBound = final;
                action.score.possibleWins -= bound == Score{};
                if (conflicts.size && branch.possible.count > 1) {
                    const Score upper = compatibleUpper({candidates.data.data + branch.possible.offset, (int)branch.possible.count}, layouts, rewards, conflicts);
                    difference = upper - branch.upper;
                    branch.upper = upper;
                } else branch.upper += difference;
                action.score.upper += difference;
                if (bound > branch.guaranteed) {
                    action.score.guaranteed += bound - branch.guaranteed;
                    branch.guaranteed = bound;
                    guarantee = std::max(guarantee, action.score.guaranteed);
                }
                if (action.score.upper + expansion.slack < std::max(guarantee, node.need)
                        || !canImprove(index)) {
                    anySkipped |= action.score.upper + expansion.slack < node.need;
                    continue;
                }

                branch.single = {};
                for (Candidate value : candidates.span(branch.possible)) branch.single = std::max(branch.single, score(value.id, value.clickLowerBound));
                action.score.singleEstimate = action.score.largestBranch = {};
                for (const Branch &group : branches.span(action.branches)) {
                    action.score.singleEstimate += group.single;
                    action.score.largestBranch = std::max(action.score.largestBranch, group.upper);
                }
                if (action.query.completed == action.query.pending.count) {
                    for (Branch &group : branches.span(action.branches)) {
                        std::size_t kept = 0;
                        for (Candidate value : candidates.span(group.possible))
                            if (score(value.id, value.clickLowerBound) != Score{}) candidates.data[group.possible.offset + kept++] = value;
                        group.possible.count = kept;
                    }
                    action.query.precise = true;
                }
                heap.push_back(index);
                std::push_heap(heap.data, heap.data + heap.size, worse);
                continue;
            }
            if (!canImprove(index)) continue;

            vector<int> &branchOrder = frame.branchOrder;
            branchOrder.size = 0;
            for (std::size_t g = action.branches.offset; g < action.branches.offset + action.branches.count; ++g)
                if (branches.data[g].possible.count) branchOrder.push_back(g);
            std::sort(branchOrder.data, branchOrder.data + branchOrder.size, [&](int a, int b) {
                const Branch &x = branches.data[a], &y = branches.data[b];
                return x.upper != y.upper ? x.upper > y.upper : a < b;
            });

            trialWins.size = 0;
            Score actual{}, left = action.score.upper;
            bool complete = true;
            for (std::size_t g = 0; g < branchOrder.size; ++g) {
                const Branch &branch = branches.data[branchOrder[g]];
                left -= branch.upper;
                const Score target = std::max(Score{}, std::max({best, node.need, guarantee}) - actual - left - (expansion.slack + expansion.slack));
                const Answer answer = branch.cached ? Cached{branch.upper, branch.cachedWins}.read(traces)
                    : search(geometry, layouts, prepared, distances, exact, traces, root, expansion,
                             {{branch.revealed, action.flags}, action.spent,
                              {candidates.data.data + branch.possible.offset, (int)branch.possible.count}, node.depth + 1, target});
                if (expansion.query.interrupted) return none;
                if (!answer.exact) { complete = false; break; }
                actual += answer.score;
                if (answer.wins.size) {
                    const std::size_t offset = trialWins.size;
                    trialWins.resize(offset + answer.wins.size);
                    std::copy_n(answer.wins.data, answer.wins.size, trialWins.data + offset);
                }
                if (actual + left + expansion.slack < std::max({best, node.need, guarantee})) { complete = false; break; }
            }
            if (!complete) {
                anySkipped |= actual + left + expansion.slack < node.need || node.need > best;
                continue;
            }
            if (improves(actual, trialWins.size, best, bestWins.size)) {
                best = actual;
                guarantee = std::max(guarantee, best);
                bestWins = trialWins;
                bestMove = action.move;
                if (sameScore(best, nodeUpper)) break;
            }
        }

        if (anySkipped && best + expansion.slack < node.need) return {{}, nodeUpper, {}, false, false};
        if (!atRoot && exact.size() < (1U << 19)) exact.emplace(key, {best, store(traces, bestWins)});
        return {bestMove, best, {bestWins.data, (int)bestWins.size}, true, sameScore(best, nodeUpper)};
    }

    vectorPool<ThrPStrategyResult::Ratio>::vector summarize(
            const vector<ThrPLayout<Words>> &layouts, span<const Candidate> initial, span<const Win> wins, std::size_t completed,
            vectorPool<Result::Ratio> &distributions, vectorPool<int> &winsByExtraClicks) {
        Workspace &workspace = getWorkspace();
        const std::size_t count = initial.size;
        vector<int> &wonAt = workspace.wonAt;
        wonAt.resize(count);
        std::fill_n(wonAt.data, count, 0);
        for (const Win &win : wins) wonAt[win.id] = win.clicks;
        vectorPool<Result::Ratio>::vector distribution = distributions.push_back();
        // initial 已按逐盘最高 ThrP 排序，相同 ThrP 的摆法连续。
        Result::Ratio *row = nullptr;
        for (std::size_t i = 0; i < count; ++i) {
            const Candidate entry = initial[i];
            const int bestClicks = entry.clickLowerBound;
            const int bv = layouts[entry.id].threeBV;
            if (!row || bv * row->denominator != bestClicks * row->numerator) {
                const int divisor = std::gcd(bv, bestClicks);
                distributions.push_back(distribution, {bv / divisor, bestClicks / divisor, winsByExtraClicks.push_back(), 0, 0});
                row = &distributions.data[distributions.data.size - 1];
            }
            const int actual = wonAt[entry.id];
            if (actual) {
                const int extra = actual - bestClicks;
                assert_(extra >= 0, "策略点击数小于同一雷图的最少点击数");
                while ((int)row->won.count <= extra) winsByExtraClicks.push_back(row->won, 0);
                ++winsByExtraClicks.data[row->won.offset + extra];
            } else if (i < completed) ++row->discarded;
            else ++row->unsearched;
        }
        return distribution;
    }
};

template struct ThrPStrategy<2>;
template struct ThrPStrategy<4>;
template struct ThrPStrategy<8>;

} // 命名空间 mss
