#include "algo/thrp_engine/bruteforce/strategy.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>
#include <type_traits>

#include "algo/thrp_engine/bruteforce/click_plans.h"
#include "algo/thrp_engine/bruteforce/layout_filter/layout_filter.h"
#include "algo/thrp_engine/bruteforce/search_moves.h"
#include "algo/thrp_engine/dom/dom.h"
#include "algo/thrp_engine/move_proof/local_check.h"
#include "core/assert.h"
#include "core/compiler.h"
#include "core/datastructure/span.h"
#include "core/datastructure/flat_hashtable.h"
#include "core/datastructure/hash.h"

namespace mss::thrp {

template <int Words> struct Strategy::Workspace {
    struct BoardHash {
        U128 operator()(const BoardState<Words> &state) const {
            unsigned long long shown = state.revealed.word(0) ^ (state.revealed.word(1) * 0x9e3779b97f4a7c15ULL);
            unsigned long long marked = state.flags.word(0) ^ (state.flags.word(1) * 0xd1b54a32d192ed03ULL);
            if constexpr (Words >= 4) {
                shown ^= (state.revealed.word(2) * 0xbf58476d1ce4e5b9ULL) ^ (state.revealed.word(3) * 0x94d049bb133111ebULL);
                marked ^= (state.flags.word(2) * 0x94d049bb133111ebULL) ^ (state.flags.word(3) * 0xbf58476d1ce4e5b9ULL);
            }
            for (int word = 4; word < Words; ++word) {
                shown = splitmix64(shown ^ state.revealed.word(word));
                marked = splitmix64(marked ^ state.flags.word(word));
            }
            return {shown, marked};
        }
    };

    template <typename Score> struct SearchBuffers {
        using Cells = thrp::Cells<Words>;
        using Estimate = ClickPlans::Estimate<Words>;

        struct Candidate {
            int id;
            int clickLowerBound; // 累计点击数下界，根部和已求出最少点击数的候选取精确值。
            int afterMoveClicks; // 走完待评估招法后的已证余击。
            bool provedAfterMove;

            Candidate(int id, int clickLowerBound) : id(id), clickLowerBound(clickLowerBound), afterMoveClicks(0), provedAfterMove(false) {}
        };

        struct Win {
            int id;
            int clicks;
        };

        struct Answer {
            SearchMoves::Step move;
            Score score;
            enum class Source { Frame, Cache };
            vectorPool<Win>::vector wins;
            Source source; // 精确缓存的切片，或产生此结果的递归帧前缀。
            bool exact;
            bool reachedUpper;
        };

        struct Cached {
            Score score;
            vectorPool<Win>::vector wins;

            Answer read() const {
                return {{}, score, wins, Answer::Source::Cache, true, false};
            }
        };

        struct Key {
            BoardState<Words> boardState;
            U128 ids;
            int spent;
            bool operator==(const Key &) const = default;
        };

        struct Hash {
            unsigned long long operator()(const Key &key) const {
                const U128 hash = BoardHash()(key.boardState);
                return splitmix64(hash.lo ^ key.ids.lo ^ splitmix64(hash.hi ^ key.ids.hi ^ key.spent));
            }
        };

        struct Rewards {
            // 危险：solve 只填实际出现的 3BV 行，评分按雷图的 3BV 读取。另为全盘安全格数写入点击上限。
            bool keepZeroPointWins;
            int offsets[Words * 64 + 1];
            int limits[Words * 64 + 1];
            vector<Score> values;

            Score at(int threeBV, int total) const {
                return total <= limits[threeBV] ? values[offsets[threeBV] + total] : Score{};
            }
        };

        struct Batch {
            const SearchMoves::Step fixed;
            int prefix, previousPrefix;
            SearchMoves::Step previousMove;
            Score previousScore, slack;
            bool interrupted;

            Batch(const Move &move) : fixed(move), prefix(1), previousPrefix(0), previousScore(), slack(), interrupted(false) {}
        };

        struct Node {
            BoardState<Words> boardState;
            int paid;
            // 根部取初始候选前缀，其余取父递归帧的分组切片。
            vectorPool<Candidate>::vector possible;
            int depth;
            Score need;
        };

        struct Branch {
            Cells revealed;
            vectorPool<Candidate>::vector possible;
            Score upper, single, guaranteed;
            vectorPool<Win>::vector cachedWins;
            bool cached;

            Branch(const Cells &revealed, vectorPool<Candidate>::vector possible)
                : revealed(revealed), possible(possible), upper(), single(), guaranteed(), cachedWins{}, cached(false) {}
        };

        struct Pending {
            int candidate, branch; // 候选在所属分支内的下标，分支在所属招法内的下标。
        };

        struct Action {
            SearchMoves::Step move;
            Cells flags;
            vectorPool<Branch>::vector branches;
            int spent;

            Score upper, singleEstimate, largestBranch, guaranteed;
            int possibleWins;
            vectorPool<Pending>::vector pending;
            int checked;

            Action(const SearchMoves::Step &move, const Cells &flags, int spent,
                   vectorPool<Branch>::vector branches, vectorPool<Pending>::vector pending)
                : move(move), flags(flags), branches(branches), spent(spent), upper(), singleEstimate(), largestBranch(),
                  guaranteed(), possibleWins(0), pending(pending), checked(0) {}

            bool precise() const { return checked == (int)pending.count; }
        };

        // 各招的分支和待查询项都引用当前递归帧的切片，生成结束后直到本帧返回期间保持段位置不变。
        struct Choices {
            vector<Action> actions;
            vector<int> heap;
            vectorPool<Branch> branches;
            vectorPool<Candidate> candidates;
            vectorPool<Pending> pending;

            void clear() {
                actions.size = heap.size = 0;
                branches.data.size = candidates.data.size = pending.data.size = 0;
            }
        };

        struct Frame {
            SearchMoves::Result<Words> trial;
            vector<int> ids;
            vector<SearchMoves::Step> moves;
            vector<Estimate> estimates;
            vector<Win> trialWins, bestWins;
            Choices choices;
        };

        // 查询键在整盘中使用雷图 ID，在可独立完成的区域中使用区域和局部雷位的共用 ID。
        struct Observation {
            BoardState<Words> boardState;
            int layout;
            bool operator==(const Observation &) const = default;
        };

        struct ObservationHash {
            unsigned long long operator()(const Observation &key) const {
                const U128 hash = BoardHash()(key.boardState);
                return splitmix64(hash.lo ^ splitmix64(hash.hi ^ key.layout));
            }
        };

        struct Distance {
            int clicks;
            bool exact; // 为假时 clicks 为已经排除的最大预算。
        };

        struct CachedEstimate {
            Cells opens, bestChords, chordMask;
            int remaining; // opens 和 bestChords 对应的余击下界。
            int chordOffset; // 池中从这里起连续保存 chordMask 置位数个代价。
        };

        struct EstimateCache {
            // 索引只存记录编号，双击代价按中心格号升序连续存放。
            FlatHashTable<Observation, int, ObservationHash> estimateIndex;
            vector<CachedEstimate> records;
            vectorPool<unsigned short> chordCosts;

            void clear() {
                estimateIndex.clear();
                records.size = chordCosts.data.size = 0;
            }

            unsigned long long allocatedBytes() const {
                return estimateIndex.allocatedBytes() + records.allocatedBytes() + chordCosts.data.allocatedBytes();
            }

            // key 尚未入表。索引、记录和代价池依次扩容，每步都计入同时存在的新旧缓冲。
            void store(const Observation &key, int remaining, const Estimate &result) {
                constexpr unsigned long long capacity = 96ULL * 1024 * 1024;
                vector<unsigned short> &costs = chordCosts.data;
                const int id = records.size, offset = costs.size;
                const int count = result.chordMask.popcount();
                const int end = offset + count;
                const unsigned long long indexBytes = estimateIndex.allocatedBytes();
                const unsigned long long savedRecords = records.allocatedBytes();
                const unsigned long long available = capacity - indexBytes - savedRecords - costs.allocatedBytes();
                // 记录和代价池均按 vector::resize 翻倍扩容，预留本次触发的新缓冲。
                const unsigned long long recordBytes = id == (int)records.capacity ? std::max(1ULL, 2ULL * id) * sizeof(CachedEstimate) : 0;
                const unsigned long long addedRecords = recordBytes ? recordBytes - savedRecords : 0;
                const int costCapacity = costs.capacity;
                const int nextCostCapacity = std::max(end, 2 * costCapacity);
                const unsigned long long costBytes = end > costCapacity ? nextCostCapacity * sizeof(unsigned short) : 0;
                const unsigned long long reserve = std::max(recordBytes, addedRecords + costBytes);
                if (reserve > available) return;
                // 扩表会释放旧索引，释放的字节可用于下一步扩容。
                std::uint64_t bytes = available - (reserve - std::min(reserve, indexBytes));
                if (!estimateIndex.emplace(key, id, bytes)) return;

                records.resize(id + 1);
                records[id] = {result.opens, result.bestChords, result.chordMask, remaining, offset};
                costs.resize(end);
                if (count) std::memcpy(costs.data + offset, result.chordCosts, count * sizeof(unsigned short));
            }
        };

        vector<SearchMoves::KnownLayout<Words>> boards;
        vector<unsigned int> conflicts;
        vector<Cells> regions;
        vector<int> rank, position, wonAt;
        Rewards rewards;
        vector<Candidate> initial;
        vector<SearchMoves::Step> rootMoves;
        vector<Win> completedWins;
        FlatHashTable<Key, Cached, Hash> exact;
        vectorPool<Win> traces;
        ClickPlans::Pool<Words> planPool;
        vector<ClickPlans::Result<Words>> plans;
        vector<int> regionIds;
        FlatHashTable<Observation, Distance, ObservationHash> distances;
        FlatHashTable<Observation, int, ObservationHash> regionalDistances;
        EstimateCache estimateCache;
        // 每步揭开新格或拔去开局已有的旗。成功双击新插的旗在各剩余雷图中都是雷，搜索不会再拔。
        Frame frames[2 * Words * 64 + 1];
    };

    LayoutFilter::Result<Words> filtered;
    SearchBuffers<Scoring::Score> goals;
    SearchBuffers<long double> points;

    template <typename Score> SearchBuffers<Score> &search() {
        if constexpr (std::is_same_v<Score, Scoring::Score>) return goals;
        else return points;
    }
};

template <int Words> MSS_NOINLINE Strategy::Workspace<Words> &Strategy::getWorkspace() {
    static thread_local Workspace<Words> workspace;
    return workspace;
}

template <int Words, typename Score>
struct Strategy::Search {
    using Estimate = ClickPlans::Estimate<Words>;
    using Plan = ClickPlans::Result<Words>;
    using Cells = thrp::Cells<Words>;
    using Coverage = typename Plan::Coverage;
    using Storage = typename Workspace<Words>::template SearchBuffers<Score>;
    using Rewards = typename Storage::Rewards;
    using Key = typename Storage::Key;
    using Hash = typename Storage::Hash;
    using Cached = typename Storage::Cached;
    using Candidate = typename Storage::Candidate;
    using Win = typename Storage::Win;
    using Answer = typename Storage::Answer;
    using Batch = typename Storage::Batch;
    using Frame = typename Storage::Frame;
    using Node = typename Storage::Node;
    using Branch = typename Storage::Branch;
    using Pending = typename Storage::Pending;
    using Action = typename Storage::Action;
    using Choices = typename Storage::Choices;
    using Observation = typename Storage::Observation;
    using ObservationHash = typename Storage::ObservationHash;
    using CachedEstimate = typename Storage::CachedEstimate;
    using EstimateCache = typename Storage::EstimateCache;
    using Distance = typename Storage::Distance;

    struct QueryResult {
        enum class Outcome { Found, OverBudget, LimitReached };
        Outcome outcome;
        int clicks; // 仅 Found 时为精确余击。
    };

    void solve(const Move &fixed, const vector<int> &requested, const Scoring::Config &scoring, Result &result) {
        prepare(scoring);
        resetQueries();
        exact.clear();
        traces.data.size = 0;
        if (!requested.size) {
            result.evaluations.push_back({fixed});
            evaluateRoot(result.evaluations[0], result);
            return;
        }

        Cells targets;
        for (int i = 0; i < (int)requested.size; ++i) targets.set(requested[i]);
        vector<int> &ids = frames[0].ids;
        ids.resize(layouts.size);
        std::iota(ids.data, ids.data + ids.size, 0);
        vector<SearchMoves::Step> &moves = rootMoves;
        SearchMoves().generate(geometry, root, boards, ids, SearchMoves::Stage::Root, moves);
        vectorPool<Result::Ratio>::vector unsearched{};
        for (int i = 0; i < (int)moves.size; ++i) {
            const SearchMoves::Step &move = moves[i];
            if (!targets.test(move.cell)) continue;
            result.evaluations.push_back({move.move()});
            Result::Evaluation &entry = result.evaluations[result.evaluations.size - 1];
            if (!result.exhausted) evaluateRoot(entry, result);
            else {
                // 预算用尽后仍保留剩余招法，共用尚未搜索的摆法分布。
                if (!unsearched.count)
                    unsearched = summarize({}, 0, result);
                entry.distribution = unsearched;
            }
        }
        if (result.evaluations.size > 1)
            std::stable_sort(result.evaluations.data, result.evaluations.data + result.evaluations.size, [&](const Result::Evaluation &a, const Result::Evaluation &b) {
                const bool aComplete = a.completed == (int)layouts.size, bComplete = b.completed == (int)layouts.size;
                if (aComplete != bComplete) return aComplete;
                if (!aComplete) return false;
                if constexpr (!std::is_floating_point_v<Score>) if (a.won != b.won) return a.won > b.won;
                return a.scoreSum > b.scoreSum;
            });
    }

    const Board::Geometry<Words> &geometry;
    const BoardState<Words> &root;
    const vector<LayoutFilter::Layout<Words>> &layouts;
    int spent, safe;
    unsigned long long queryLimit;
    const std::function<void(const unsigned long long &)> &progress;

    vector<SearchMoves::KnownLayout<Words>> &boards;
    vector<unsigned int> &conflicts;
    vector<Cells> &regions;
    vector<int> &rank;
    Rewards &rewards;
    vector<Candidate> &initial;
    vector<SearchMoves::Step> &rootMoves;
    vector<Win> &completedWins;
    FlatHashTable<Key, Cached, Hash> &exact;
    vectorPool<Win> &traces;
    Frame (&frames)[2 * Words * 64 + 1];

    vector<Plan> &plans;
    ClickPlans::Pool<Words> &planPool;
    FlatHashTable<Observation, Distance, ObservationHash> &distances;
    vector<int> &regionIds;
    FlatHashTable<Observation, int, ObservationHash> &regionalDistances;
    EstimateCache &estimateCache;
    unsigned long long queries;

    Score score(int id, int total) const { return rewards.at(layouts[id].threeBV, total); }

    void resetQueries() {
        distances.clear();
        regionalDistances.clear();
        estimateCache.clear();
        planPool.clear();
        plans.resize(boards.size);
        std::fill_n(plans.data, plans.size, Plan{});
        regionIds.size = 0;
        const int count = regions.size;
        if (count < 2) return;
        regionIds.resize(boards.size * count);
        for (int id = 0; id < (int)boards.size; ++id) {
            for (int i = 0; i < count; ++i) {
                const Cells &cells = regions[i];
                const Cells mines = boards[id].mines & cells;
                int first = 0;
                while (first < id && (boards[first].mines & cells) != mines) ++first;
                regionIds[id * count + i] = first * count + i;
            }
        }
    }

    // 证优只看哪些首招能达到下界，命中时不读取双击代价。
    template <bool NeedChordCosts = true>
    void estimate(int id, const BoardState<Words> &boardState, int remaining, bool completeOnly, Estimate &result) {
        const Plan &plan = plans[id];
        if (!plan.hasPlans() || (completeOnly && plan.coverage != Coverage::Complete)) {
            result.coverage = Coverage::Unavailable;
            return;
        }
        const Observation key{boardState, id};
        ClickPlans planner;
        if (const int *index = estimateCache.estimateIndex.find(key)) {
            CachedEstimate &saved = estimateCache.records[*index];
            result.coverage = plan.coverage;
            if constexpr (NeedChordCosts) {
                result.chordMask = saved.chordMask;
                const int count = saved.chordMask.popcount();
                if (count) std::memcpy(result.chordCosts, estimateCache.chordCosts.data.data + saved.chordOffset, count * sizeof(unsigned short));
            }
            // 双击代价只依赖观测。下界变化时仅刷新能达到该下界的首招。
            if (saved.remaining == remaining) {
                result.opens = saved.opens;
                result.bestChords = saved.bestChords;
            } else {
                planner.refreshFirstMoves(geometry, boardState, plan, planPool, remaining, result);
                saved.opens = result.opens;
                saved.bestChords = result.bestChords;
                saved.remaining = remaining;
            }
            return;
        }

        planner.estimate(geometry, boardState, plan, planPool, remaining, result);
        estimateCache.store(key, remaining, result);
    }

    QueryResult minimum(int id, const BoardState<Words> &boardState, int budget, bool proved, int provedClicks) {
        using Outcome = typename QueryResult::Outcome;
        constexpr QueryResult overBudget{Outcome::OverBudget, 0};
        const Observation key{boardState, id};
        if (const Distance *cached = distances.find(key)) {
            if (cached->exact && cached->clicks <= budget) return {Outcome::Found, cached->clicks};
            if (cached->exact || cached->clicks >= budget) return overBudget;
        } else {
            if (queries == queryLimit) return {Outcome::LimitReached, 0};
            ++queries;
        }
        const SearchMoves::KnownLayout<Words> &board = boards[id];
        Plan &plan = plans[id];
        ClickPlans planner;
        int clicks = 0;
        if (proved) clicks = provedClicks;
        else {
            if (plan.coverage == Coverage::Untried) {
                const LayoutFilter::Layout<Words> &layout = layouts[id];
                plan = planner.build(geometry, board.mines, root,
                                     layout.remaining, rewards.limits[layout.threeBV] - spent, planPool);
            }
            if (plan.coverage == Coverage::Complete) {
                const ClickPlans::Minimum minimum = planner.minimum(geometry, boardState, plan, planPool, budget);
                if (!minimum.found) {
                    distances[key] = {budget, false};
                    return overBudget;
                }
                clicks = minimum.clicks;
            } else if (regions.size < 2) clicks = ThrPDom().minimum(geometry.board, board.mines, boardState);
            else {
                const Cells safeCells = Cells(geometry.board.cells) & ~board.mines;
                const Cells hidden = safeCells & ~boardState.revealed;
                for (int i = 0; i < (int)regions.size; ++i) {
                    const Cells &region = regions[i];
                    if (!(region & hidden).any()) continue;
                    const BoardState<Words> local{boardState.revealed & region, boardState.flags & region};
                    const Observation key{local, regionIds[id * regions.size + i]};
                    if (const int *known = regionalDistances.find(key)) clicks += *known;
                    else {
                        // 区外安全格视为已开，只计算当前区域。
                        const BoardState<Words> isolated{local.revealed | (safeCells & ~region), local.flags};
                        const int value = ThrPDom().minimum(geometry.board, board.mines, isolated);
                        regionalDistances.emplace(key, value);
                        clicks += value;
                    }
                }
            }
        }
        distances[key] = {clicks, true};
        return clicks <= budget ? QueryResult{Outcome::Found, clicks} : overBudget;
    }

    void prepare(const Scoring::Config &scoring) {
        const int cells = geometry.board.cells;
        boards.resize(layouts.size);
        initial.resize(layouts.size);
        rank.resize(layouts.size);
        bool used[Words * 64 + 1]{};
        for (int i = 0; i < (int)layouts.size; ++i) {
            boards[i].assign(geometry, layouts[i].mines);
            initial[i] = {i, spent + layouts[i].remaining};
            used[layouts[i].threeBV] = true;
            if ((i & 4095) == 0 && progress) progress(0);
        }
        conflicts.size = 0;
        regions.size = 0;
        if (layouts.size > 1 && layouts.size <= 32) {
            conflicts.resize(layouts.size);
            std::fill_n(conflicts.data, conflicts.size, 0);
            bool anyConflict = false;
            for (int a = 0; a < (int)layouts.size; ++a) {
                for (int b = a + 1; b < (int)layouts.size; ++b) {
                    const SearchMoves::KnownLayout<Words> &left = boards[a], &right = boards[b];
                    int cell = 0;
                    for (; cell < cells; ++cell)
                        if (left.digitsDifferOnSafeCell(right, cell)) break;
                    if (cell != cells) continue;
                    // 两张图的共同安全格全同，第一次能分辨它们的点击必定炸掉其中一张。
                    conflicts[a] |= 1U << b;
                    conflicts[b] |= 1U << a;
                    anyConflict = true;
                }
            }
            if (!anyConflict) conflicts.size = 0;
            findRegions();
        }
        // 存活路径上每个安全格只揭一次，双击新插的旗都是已证雷，只可能再拔根部带入的旗。
        const int pathLimit = spent + cells - root.revealed.popcount() + root.flags.popcount();
        auto clickLimit = [&](int bv) {
            return scoring.minThrPPercent ? 100 * bv / scoring.minThrPPercent : pathLimit;
        };
        rewards.keepZeroPointWins = !scoring.minThrPPercent && scoring.mode == Scoring::Config::Mode::Ceff;
        rewards.limits[safe] = clickLimit(safe);
        int entries = 0;
        for (int bv = 0; bv <= safe; ++bv) {
            if (!used[bv]) continue;
            rewards.offsets[bv] = entries - spent;
            rewards.limits[bv] = clickLimit(bv);
            entries += rewards.limits[bv] - spent + 1;
        }
        rewards.values.resize(entries);
        Scoring scorer;
        for (int bv = 0; bv <= safe; ++bv) {
            if (!used[bv]) continue;
            const int offset = rewards.offsets[bv];
            for (int t = spent; t <= rewards.limits[bv]; ++t) {
                const Scoring::Score value = scorer.score(bv, t, geometry.board.rows, geometry.board.cols, geometry.board.mines, scoring);
                Score &entry = rewards.values[offset + t];
                if constexpr (!std::is_floating_point_v<Score>) entry = value;
                else entry = value.points;
            }
        }

        std::sort(initial.data, initial.data + initial.size, [&](Candidate a, Candidate b) {
            const int left = layouts[a.id].threeBV * b.clickLowerBound, right = layouts[b.id].threeBV * a.clickLowerBound;
            return left != right ? left > right : a.id < b.id;
        });
        for (int i = 0; i < (int)initial.size; ++i) rank[initial[i].id] = i;
    }

    span<const Candidate> candidatesIn(const Node &node) const {
        if (!node.depth) return {initial.data, (int)node.possible.count};
        const vectorPool<Candidate> &candidates = frames[node.depth - 1].choices.candidates;
        return {candidates.span(node.possible).begin(), (int)node.possible.count};
    }

    span<const Win> winsIn(const Answer &answer, int depth) const {
        if (answer.source == Answer::Source::Cache) return {traces.span(answer.wins).begin(), (int)answer.wins.count};
        return {frames[depth].bestWins.data, (int)answer.wins.count};
    }

    void evaluateRoot(Result::Evaluation &entry, Result &result) {
        constexpr long double eps = std::numeric_limits<long double>::epsilon();
        Batch batch(entry.move);
        completedWins.size = 0;

        const int count = initial.size;
        for (;;) {
            const unsigned long long before = queries;
            if (progress) progress(before);
            Score upper{};
            for (int i = 0; i < batch.prefix; ++i) upper += score(initial[i].id, initial[i].clickLowerBound);
            // 达标摆法数是整数，只给浮点分数留舍入余量。
            if constexpr (!std::is_floating_point_v<Score>) batch.slack = {0, upper.points * batch.prefix * 64 * eps};
            else batch.slack = upper * batch.prefix * 64 * eps;
            // 扩批后，同一局面、旗位、候选集合和已用点击数的精确策略仍然有效。
            const Answer answer = search(batch, {root, spent, {0, (unsigned int)batch.prefix}, 0, {}});
            if (batch.interrupted) break;
            batch.previousMove = answer.move;
            batch.previousScore = answer.score;
            entry.reachedUpperBound = answer.reachedUpper;
            const span<const Win> wins = winsIn(answer, 0);
            completedWins.resize(wins.size);
            if (wins.size) std::copy_n(wins.data, wins.size, completedWins.data);
            entry.completed = batch.prefix;
            if (batch.prefix == count) break;
            int next = batch.prefix + std::min(batch.prefix, count - batch.prefix);
            const unsigned long long queried = queries;
            if (batch.previousPrefix && next < count && queried > before) {
                // 查询额度与新增摆法数相乘需要超过 32 位的范围。
                const unsigned long long remaining = queryLimit - queried;
                const unsigned long long capacity = remaining * (batch.prefix - batch.previousPrefix) / (queried - before);
                if (capacity < (unsigned long long)(next - batch.prefix)) {
                    const int minimum = (batch.prefix + 4) / 5;
                    const int estimated = capacity / 2;
                    next = batch.prefix + std::max(minimum, estimated);
                }
            }
            batch.previousPrefix = batch.prefix;
            batch.prefix = next;
        }
        result.exhausted |= batch.interrupted;
        if constexpr (std::is_floating_point_v<Score>) entry.scoreSum = batch.previousScore;
        else entry.scoreSum = batch.previousScore.points;
        entry.won = completedWins.size;
        entry.reachedUpperBound &= !batch.interrupted;
        result.queries = queries;
        if (progress) progress(result.queries);
        entry.distribution = summarize(completedWins, entry.completed, result);
        if (batch.fixed.kind == Move::Kind::None) entry.move = batch.previousMove.move();
    }

    Score compatibleUpper(span<const Candidate> possible) const {
        unsigned int remaining = 0;
        Score byId[32], upper{};
        for (Candidate entry : possible) {
            remaining |= 1U << entry.id;
            byId[entry.id] = score(entry.id, entry.clickLowerBound);
            upper += byId[entry.id];
        }
        // 每张图至多参加一次扣减；互斥两张图的满分最多拿其中较高的一个。
        while (remaining) {
            const int a = std::countr_zero(remaining);
            remaining &= remaining - 1;
            const unsigned int rivals = conflicts[a] & remaining;
            if (!rivals) continue;
            const int b = std::countr_zero(rivals);
            remaining &= ~(1U << b);
            upper -= std::min(byId[a], byId[b]);
        }
        return upper;
    }

    typename vectorPool<Win>::vector store(const vector<Win> &wins) {
        const typename vectorPool<Win>::vector result{traces.data.size, wins.size};
        traces.data.resize(result.offset + result.count);
        if (wins.size) std::memcpy(traces.data.data + result.offset, wins.data, wins.size * sizeof(Win));
        return result;
    }

    int regionRoot(int (&parent)[Words * 64], int cell) const {
        while (parent[cell] != cell) {
            parent[cell] = parent[parent[cell]];
            cell = parent[cell];
        }
        return cell;
    }

    void findRegions() {
        const int cells = geometry.board.cells;
        Cells allMines(cells), anyMines, zeros;
        for (int i = 0; i < (int)boards.size; ++i) {
            allMines &= boards[i].mines;
            anyMines |= boards[i].mines;
            zeros |= boards[i].zeros;
        }
        const Cells covered = Cells(cells) & ~root.revealed;
        const Cells expands = ((anyMines & ~allMines) | zeros) & covered;
        int parent[Words * 64];
        std::iota(parent, parent + cells, 0);
        // 雷位会改变邻格数字，零会展开。能共用旗的多格双击也须在同一区域。
        for (int cell = 0; cell < cells; ++cell) {
            Cells group = geometry.adjacent()[cell] & covered;
            bool link = expands.test(cell);
            if (!link && group.popcount() >= 2)
                for (int i = 0; i < (int)boards.size && !link; ++i) {
                    const SearchMoves::KnownLayout<Words> &board = boards[i];
                    link = board.hasPositiveDigit(cell) && (group & ~board.mines).popcount() >= 2;
                }
            if (!link || !group.any()) continue;
            if (covered.test(cell)) group.set(cell);
            const int root = regionRoot(parent, group.firstSetBit());
            group.forEachSetBit([&](int id) { parent[regionRoot(parent, id)] = root; });
        }
        // 只保留含安全格的区域，按各区首个非确定雷格的顺序发号。
        int area[Words * 64];
        std::fill_n(area, cells, -1);
        (covered & ~allMines).forEachSetBit([&](int cell) {
            int &id = area[regionRoot(parent, cell)];
            if (id >= 0) return;
            id = regions.size;
            regions.push_back({});
        });
        covered.forEachSetBit([&](int cell) {
            const int id = area[regionRoot(parent, cell)];
            if (id >= 0) regions[id].set(cell);
        });
    }

    bool provePair(const Node &node, Candidate a, Candidate b) {
        if (!plans[a.id].hasPlans() || !plans[b.id].hasPlans()) return false;
        const int cells = geometry.board.cells;
        const vector<Cells> &adjacent = geometry.adjacent();
        const SearchMoves::KnownLayout<Words> &boardA = boards[a.id], &boardB = boards[b.id];
        SearchMoves::Result<Words> &trial = frames[node.depth].trial;
        const int ids[]{a.id, b.id};
        const Cells commonSafe = Cells(cells) & ~(boardA.mines | boardB.mines);
        BoardState<Words> boardState = node.boardState;
        int paid = node.paid;
        while (paid < std::min(a.clickLowerBound, b.clickLowerBound)) {
            const Cells hidden = commonSafe & ~boardState.revealed;
            const int remainingA = a.clickLowerBound - paid, remainingB = b.clickLowerBound - paid;
            Estimate choiceA, choiceB;
            estimate<false>(a.id, boardState, remainingA, false, choiceA);
            estimate<false>(b.id, boardState, remainingB, false, choiceB);
            BoardState<Words> next;
            int nextPaid = 0, largest = 0;
            const Cells opens = choiceA.opens & choiceB.opens & hidden & ~boardState.flags;
            Cells candidates = opens | (choiceA.bestChords & choiceB.bestChords & boardState.revealed);
            while (candidates.any()) {
                const int cell = candidates.firstSetBit();
                candidates.reset(cell);
                SearchMoves::Step move;
                if (hidden.test(cell)) {
                    move = {Move::Kind::Open, cell};
                } else {
                    if (!boardA.digits[cell] || (adjacent[cell] & hidden).popcount() < 2) continue;
                    const Cells mines = adjacent[cell] & boardA.mines;
                    if (mines != (adjacent[cell] & boardB.mines)) continue;
                    const std::uint8_t added = geometry.neighborFlags(cell, mines & ~boardState.flags);
                    const std::uint8_t removed = geometry.neighborFlags(cell, boardState.flags & ~mines);
                    move = {Move::Kind::Chord, cell, added, removed};
                }
                const int total = paid + move.clicks();
                if (total > a.clickLowerBound || total > b.clickLowerBound) continue;
                SearchMoves().group(geometry, boardState, boards, {ids, 2}, move, trial);
                if (trial.layouts.data.size != 2) continue;
                if (trial.groups.size > 1) return true;
                const Cells opened = trial.groups[0].revealed & ~boardState.revealed;
                const int count = opened.popcount();
                if (count > largest) {
                    largest = count;
                    next = {trial.groups[0].revealed, trial.flags};
                    nextPaid = total;
                }
            }
            if (!largest) return false;
            boardState = next;
            paid = nextPaid;
        }
        return boardState.revealed.popcount() == safe;
    }

    bool sameScore(Score a, Score b, Score slack) const {
        if constexpr (!std::is_floating_point_v<Score>) return a.goals == b.goals && std::abs(a.points - b.points) <= slack.points;
        else return std::abs(a - b) <= slack;
    }

    bool improves(Score a, int aw, Score b, int bw) const {
        constexpr long double eps = std::numeric_limits<long double>::epsilon();
        if constexpr (!std::is_floating_point_v<Score>) {
            if (a.goals != b.goals) return a.goals > b.goals;
            return a.points > b.points + 32 * eps * std::max(aw, bw) * std::max(a.points, b.points);
        } else {
            if (rewards.keepZeroPointWins && !bw && aw && a == b) return true;
            if (a == (long double)aw && b == (long double)bw) return aw > bw;
            return a > b + 32 * eps * std::max(aw, bw) * std::max(a, b);
        }
    }

    struct ActionPriority {
        const vector<Action> &actions;
        bool atRoot;
        const SearchMoves::Step &previousMove;

        bool operator()(int a, int b) const {
            const Action &x = actions[a], &y = actions[b];
            if (x.upper != y.upper) return x.upper < y.upper;
            const bool xPreferred = atRoot && x.move == previousMove, yPreferred = atRoot && y.move == previousMove;
            if (xPreferred != yPreferred) return yPreferred;
            if (x.precise() != y.precise()) return y.precise();
            if (x.singleEstimate != y.singleEstimate) return x.singleEstimate < y.singleEstimate;
            if (x.largestBranch != y.largestBranch) return x.largestBranch > y.largestBranch;
            return a > b;
        }
    };

    Move proveContinuation(const Node &node, Cells &decisions) {
        const span<const Candidate> possibleHere = candidatesIn(node);
        const Cells all(geometry.board.cells);
        Cells mines = all, safe = all, possibleZeros;
        for (Candidate entry : possibleHere) {
            const SearchMoves::KnownLayout<Words> &board = boards[entry.id];
            mines &= board.mines;
            safe &= ~board.mines;
            possibleZeros |= board.zeros;
        }
        const SearchMoves::KnownLayout<Words> &example = boards[possibleHere[0].id];
        const Move proved = LocalCheck().prove(geometry, node.boardState, example.digits,
                                              mines, safe, possibleZeros);
        if (proved.kind != Move::Kind::None) return proved;
        const Cells variable = all & ~(mines | safe);
        for (int i = 0; i < (int)regions.size; ++i)
            if ((regions[i] & variable).any()) decisions |= regions[i];
        return proved;
    }

    void preferDecisionRegion(const BoardState<Words> &boardState, const Cells &decisions, vector<SearchMoves::Step> &moves) {
        if (!decisions.any()) return;
        // 只要有招能触到仍需区分雷位的区域，已知雷位的独立区域可留到最后处理。
        const Cells hidden = decisions & ~boardState.revealed;
        int kept = 0;
        for (int i = 0; i < (int)moves.size; ++i) {
            const SearchMoves::Step move = moves[i];
            const bool chord = move.kind == Move::Kind::Chord;
            if (decisions.test(move.cell) || (chord && (geometry.adjacent()[move.cell] & hidden).any())) moves[kept++] = move;
        }
        if (kept) moves.size = kept;
    }

    Score buildChoices(const Batch &batch, const Node &node, Choices &choices) {
        const span<const Candidate> possibleHere = candidatesIn(node);
        using Kind = Move::Kind;
        Frame &frame = frames[node.depth];
        Storage &workspace = Strategy().getWorkspace<Words>().template search<Score>();
        vector<int> &ids = frame.ids, &position = workspace.position;
        position.resize(layouts.size);
        ids.resize(possibleHere.size);
        for (int i = 0; i < possibleHere.size; ++i) {
            const int id = possibleHere[i].id;
            ids[i] = id;
            position[id] = i;
        }
        const bool atRoot = node.depth == 0;
        Cells decisions;
        const SearchMoves::Step forced = atRoot ? batch.fixed : SearchMoves::Step(proveContinuation(node, decisions));
        const bool proved = !atRoot && forced.kind != Kind::None;

        vector<SearchMoves::Step> &moves = frame.moves;
        if (forced.kind != Kind::None) {
            moves.size = 0;
            moves.push_back(forced);
        } else {
            const SearchMoves::Stage stage = atRoot ? SearchMoves::Stage::Root : SearchMoves::Stage::Continuation;
            SearchMoves().generate(geometry, node.boardState, boards, ids, stage, moves);
            preferDecisionRegion(node.boardState, decisions, moves);
        }

        vector<Estimate> &estimates = frame.estimates;
        if (!proved) {
            estimates.resize(possibleHere.size);
            for (int i = 0; i < possibleHere.size; ++i) {
                const Candidate entry = possibleHere[i];
                // 余击下界超过逐盘最优时，根最优方案无法再缩紧它。
                const bool completeOnly = entry.clickLowerBound > spent + layouts[entry.id].remaining;
                estimate(entry.id, node.boardState, entry.clickLowerBound - node.paid, completeOnly, estimates[i]);
            }
        }
        SearchMoves::Result<Words> &trial = frame.trial;
        vector<Action> &actions = choices.actions;
        vectorPool<Branch> &branches = choices.branches;
        vectorPool<Candidate> &candidates = choices.candidates;
        vectorPool<Pending> &pending = choices.pending;
        vector<int> &heap = choices.heap;
        choices.clear();

        Score guarantee{};
        SearchMoves searchMoves;
        for (int i = 0; i < (int)moves.size; ++i) {
            const SearchMoves::Step &move = moves[i];
            const int spent = node.paid + move.clicks();
            if (spent > rewards.limits[safe]) continue;
            searchMoves.group(geometry, node.boardState, boards, {ids.data, (int)ids.size}, move, trial);
            const int direct = trial.directReveals;
            // 只有直接揭开至少两个邻格的双击才进入点击方案。
            const bool useEstimate = !proved && (move.kind == Kind::Open || move.kind == Kind::Unflag ||
                                                   direct - move.openBeforeChord >= 2);
            Action action(move, trial.flags, spent, branches.push_back(), pending.push_back());
            for (int g = 0; g < (int)trial.groups.size; ++g) {
                const typename SearchMoves::Result<Words>::Group &group = trial.groups[g];
                const bool finished = group.revealed.popcount() == safe;
                Branch branch(group.revealed, candidates.push_back());
                U128Hasher ids;
                for (int id : trial.layouts.span(group.layouts)) {
                    const int index = position[id];
                    const int lower = possibleHere[index].clickLowerBound;
                    int minimum = std::max(lower, spent + !finished);
                    Candidate candidate(id, minimum);
                    if (useEstimate) {
                        const LayoutFilter::Layout<Words> &layout = layouts[id];
                        const int rootRemaining = this->spent + layout.remaining - node.paid;
                        const typename Estimate::Bound bound = estimates[index].bound(move, lower - node.paid, rootRemaining);
                        minimum = std::max(minimum, node.paid + bound.clicks);
                        if (bound.exact) {
                            candidate.provedAfterMove = true;
                            candidate.afterMoveClicks = minimum - spent;
                        }
                    }
                    const Score upper = score(id, minimum);
                    if (upper == Score{} && !rewards.keepZeroPointWins) continue;
                    candidate.clickLowerBound = minimum;
                    candidates.push_back(branch.possible, candidate);
                    ids.mix(id);
                    branch.upper += upper;
                    branch.single = std::max(branch.single, upper);
                }
                const int count = branch.possible.count;
                if (!count) continue;
                if (conflicts.size && count > 1) {
                    const span<const Candidate> possible{candidates.data.data + branch.possible.offset, (int)count};
                    branch.upper = compatibleUpper(possible);
                }
                const BoardState<Words> observation{group.revealed, trial.flags};
                const Key key{observation, ids.finalize(), spent};
                if (const Cached *known = exact.find(key)) {
                    branch.cached = true;
                    branch.cachedWins = known->wins;
                    branch.upper = branch.single = branch.guaranteed = known->score;
                } else if (finished) branch.guaranteed = branch.single = branch.upper;
                else if (proved) branch.guaranteed = branch.single;
                else {
                    const int branchId = action.branches.count;
                    for (int j = 0; j < count; ++j)
                        pending.push_back(action.pending, {j, branchId});
                }
                branches.push_back(action.branches, branch);
                action.upper += branch.upper;
                action.guaranteed += branch.guaranteed;
                action.singleEstimate += branch.single;
                action.largestBranch = std::max(action.largestBranch, branch.upper);
                action.possibleWins += count;
            }
            if (!action.possibleWins) continue;
            guarantee = std::max(guarantee, action.guaranteed);
            if (!action.precise()) {
                const span<Pending> toCheck{pending.data.data + action.pending.offset, (int)action.pending.count};
                std::sort(toCheck.begin(), toCheck.end(), [&](const Pending &a, const Pending &b) {
                    const Branch &left = branches.span(action.branches)[a.branch], &right = branches.span(action.branches)[b.branch];
                    const Candidate &x = candidates.span(left.possible)[a.candidate], &y = candidates.span(right.possible)[b.candidate];
                    const int difference = layouts[x.id].threeBV * y.clickLowerBound - layouts[y.id].threeBV * x.clickLowerBound;
                    if (difference) return difference > 0;
                    return a.branch != b.branch ? a.branch < b.branch : x.id < y.id;
                });
            }
            heap.push_back(actions.size);
            actions.push_back(action);
        }
        return guarantee;
    }

    bool tighten(Batch &batch, Action &action, Choices &choices, Score &guarantee, Score target, Score best, int wins) {
        const Pending &item = choices.pending.data[action.pending.offset + action.checked++];
        vectorPool<Candidate> &candidates = choices.candidates;
        vectorPool<Branch> &branches = choices.branches;
        Branch &branch = branches.span(action.branches)[item.branch];
        Candidate &entry = candidates.span(branch.possible)[item.candidate];
        const BoardState<Words> boardState{branch.revealed, action.flags};
        const LayoutFilter::Layout<Words> &layout = layouts[entry.id];
        const int limit = rewards.limits[layout.threeBV];
        const unsigned long long before = queries;
        const QueryResult remaining = minimum(entry.id, boardState, limit - action.spent, entry.provedAfterMove, entry.afterMoveClicks);
        using Status = typename QueryResult::Outcome;
        if (remaining.outcome == Status::LimitReached) {
            batch.interrupted = true;
            return false;
        }
        if (queries != before && !(queries & 255) && progress) progress(queries);
        // 超预算时只能证明总击至少达到第一个超出上限的值。
        const int total = remaining.outcome == Status::Found ? action.spent + remaining.clicks : limit + 1;
        const Score tightened = score(entry.id, total);
        const Score beforeBranch = branch.upper;
        const Score difference = tightened - score(entry.id, entry.clickLowerBound);
        entry.clickLowerBound = total;
        action.possibleWins -= tightened == Score{} && !rewards.keepZeroPointWins;
        Score change = difference;
        if (conflicts.size && branch.possible.count > 1) {
            branch.upper = compatibleUpper({candidates.data.data + branch.possible.offset, (int)branch.possible.count});
            change = branch.upper - beforeBranch;
        } else branch.upper += difference;
        action.upper += change;
        if (tightened > branch.guaranteed) {
            action.guaranteed += tightened - branch.guaranteed;
            branch.guaranteed = tightened;
        }
        guarantee = std::max(guarantee, action.guaranteed);
        if (action.upper + batch.slack < std::max(guarantee, target) || (wins && !improves(action.upper, action.possibleWins, best, wins))) return false;

        branch.single = {};
        for (Candidate value : candidates.span(branch.possible))
            branch.single = std::max(branch.single, score(value.id, value.clickLowerBound));
        action.singleEstimate = action.largestBranch = {};
        for (const Branch &group : branches.span(action.branches)) {
            action.singleEstimate += group.single;
            action.largestBranch = std::max(action.largestBranch, group.upper);
        }
        if (action.precise() && !rewards.keepZeroPointWins) for (Branch &group : branches.span(action.branches)) {
            int kept = 0;
            for (Candidate value : candidates.span(group.possible))
                if (score(value.id, value.clickLowerBound) != Score{}) candidates.data[group.possible.offset + kept++] = value;
            group.possible.count = kept;
        }
        return true;
    }

    Answer search(Batch &batch, const Node &node) {
        const span<const Candidate> possibleHere = candidatesIn(node);
        Frame &frame = frames[node.depth];
        vector<Win> &trialWins = frame.trialWins, &bestWins = frame.bestWins;
        const Answer none{{}, {}, {}, Answer::Source::Frame, true, false};
        const bool atRoot = node.depth == 0;
        if (!possibleHere.size) return none;
        if (node.boardState.revealed.popcount() == safe || (!atRoot && possibleHere.size == 1)) {
            bestWins.size = 0;
            Score upper{};
            for (Candidate entry : possibleHere) {
                bestWins.push_back({entry.id, entry.clickLowerBound});
                upper += score(entry.id, entry.clickLowerBound);
            }
            return {{}, upper, {0, bestWins.size}, Answer::Source::Frame, true, true};
        }

        Score nodeUpper{}, extraUpper{}, bestSingle{};
        U128Hasher identities;
        int old = 0;
        for (Candidate entry : possibleHere) {
            const Score upper = score(entry.id, entry.clickLowerBound);
            nodeUpper += upper;
            bestSingle = std::max(bestSingle, upper);
            if (rank[entry.id] < (int)batch.previousPrefix) ++old;
            else extraUpper += upper;
        }
        // 固定根招可能踩雷或多花点击，逐盘最优分只在可自由选招时才是下界。
        Score guarantee = atRoot ? batch.previousScore : Score{};
        if (!atRoot || batch.fixed.kind == Move::Kind::None) guarantee = std::max(guarantee, bestSingle);
        if (conflicts.size && possibleHere.size > 1) nodeUpper = compatibleUpper(possibleHere);
        // group 和后续筛选都保持组内输入顺序，上一批的候选恰好是当前组的前 old 项。
        for (int i = 0; i < old; ++i) identities.mix(possibleHere[i].id);
        const Key older{node.boardState, identities.finalize(), node.paid};
        for (int i = old; i < possibleHere.size; ++i) identities.mix(possibleHere[i].id);
        const Key key{node.boardState, identities.finalize(), node.paid};
        if (!atRoot) {
            if (const Cached *cached = exact.find(key)) return cached->read();
            if (old && old != possibleHere.size)
                if (const Cached *cached = exact.find(older)) {
                    nodeUpper = std::min(nodeUpper, cached->score + extraUpper);
                    guarantee = std::max(guarantee, cached->score);
                }
            if (nodeUpper + batch.slack < node.need) return {{}, nodeUpper, {}, Answer::Source::Frame, false, false};
            if (possibleHere.size == 2) {
                const Candidate a = possibleHere[0], b = possibleHere[1];
                const bool exclusive = conflicts.size && (conflicts[a.id] & (1U << b.id));
                if (exclusive || provePair(node, a, b)) {
                    bestWins.size = 0;
                    if (exclusive) {
                        const Score left = score(a.id, a.clickLowerBound), right = score(b.id, b.clickLowerBound);
                        const Candidate best = left >= right ? a : b;
                        bestWins.push_back({best.id, best.clickLowerBound});
                        nodeUpper = std::max(left, right);
                    } else {
                        for (Candidate entry : possibleHere) bestWins.push_back({entry.id, entry.clickLowerBound});
                    }
                    exact.emplace(key, {nodeUpper, store(bestWins)});
                    return {{}, nodeUpper, {0, bestWins.size}, Answer::Source::Frame, true, true};
                }
            }
        }

        Choices &choices = frame.choices;
        guarantee = std::max(guarantee, buildChoices(batch, node, choices));
        bestWins.size = 0;
        vector<Action> &actions = choices.actions;
        vector<int> &heap = choices.heap;
        vectorPool<Branch> &branches = choices.branches;

        const ActionPriority worse{actions, atRoot, batch.previousMove};
        if (heap.size) std::make_heap(heap.data, heap.data + heap.size, worse);
        Score best{};
        SearchMoves::Step bestMove;
        bool anySkipped = false;
        while (heap.size) {
            const int index = heap[0];
            Action &action = actions[index];
            if (action.upper + batch.slack < std::max({best, node.need, guarantee})) {
                anySkipped |= action.upper + batch.slack < node.need;
                break;
            }
            std::pop_heap(heap.data, heap.data + heap.size, worse);
            --heap.size;
            if (bestWins.size && !improves(action.upper, action.possibleWins, best, bestWins.size)) continue;

            if (!action.precise()) {
                if (!tighten(batch, action, choices, guarantee, node.need, best, bestWins.size)) {
                    if (batch.interrupted) return none;
                    anySkipped |= action.upper + batch.slack < node.need;
                    continue;
                }
                heap.push_back(index);
                std::push_heap(heap.data, heap.data + heap.size, worse);
                continue;
            }

            const span<Branch> ordered{branches.data.data + action.branches.offset, (int)action.branches.count};
            std::sort(ordered.begin(), ordered.end(), [](const Branch &a, const Branch &b) {
                return a.upper != b.upper ? a.upper > b.upper : a.possible.offset < b.possible.offset;
            });

            trialWins.size = 0;
            Score actual{}, left = action.upper;
            bool complete = true;
            for (const Branch &branch : branches.span(action.branches)) {
                if (!branch.possible.count) continue;
                left -= branch.upper;
                const Score target = std::max(Score{}, std::max({best, node.need, guarantee}) - actual - left - (batch.slack + batch.slack));
                const BoardState<Words> observation{branch.revealed, action.flags};
                const Node child{observation, action.spent, branch.possible, node.depth + 1, target};
                const Answer answer = branch.cached ? Cached{branch.upper, branch.cachedWins}.read()
                                                    : search(batch, child);
                if (batch.interrupted) return none;
                if (!answer.exact) { complete = false; break; }
                actual += answer.score;
                const span<const Win> wins = winsIn(answer, child.depth);
                if (wins.size) {
                    const int offset = trialWins.size;
                    trialWins.resize(offset + wins.size);
                    std::copy_n(wins.data, wins.size, trialWins.data + offset);
                }
                if (actual + left + batch.slack < std::max({best, node.need, guarantee})) { complete = false; break; }
            }
            if (!complete) {
                anySkipped |= actual + left + batch.slack < node.need || node.need > best;
                continue;
            }
            if (improves(actual, trialWins.size, best, bestWins.size)) {
                best = actual;
                guarantee = std::max(guarantee, best);
                bestWins = trialWins;
                bestMove = action.move;
                if (sameScore(best, nodeUpper, batch.slack)) break;
            }
        }

        if (anySkipped && best + batch.slack < node.need) return {{}, nodeUpper, {}, Answer::Source::Frame, false, false};
        if (!atRoot && exact.size() < (1U << 19)) exact.emplace(key, {best, store(bestWins)});
        return {bestMove, best, {0, bestWins.size}, Answer::Source::Frame, true, sameScore(best, nodeUpper, batch.slack)};
    }

    vectorPool<Result::Ratio>::vector summarize(const vector<Win> &wins, int completed, Result &result) {
        vectorPool<Result::Ratio> &distributions = result.distributions;
        vectorPool<int> &winsByExtraClicks = result.winsByExtraClicks;
        Storage &workspace = Strategy().getWorkspace<Words>().template search<Score>();
        const int count = initial.size;
        vector<int> &wonAt = workspace.wonAt;
        wonAt.resize(count);
        std::fill_n(wonAt.data, count, 0);
        for (int i = 0; i < (int)wins.size; ++i) wonAt[wins[i].id] = wins[i].clicks;
        vectorPool<Result::Ratio>::vector distribution = distributions.push_back();
        // initial 已按逐盘最高 ThrP 排序，相同 ThrP 的摆法连续。
        for (int i = 0; i < count; ++i) {
            const Candidate entry = initial[i];
            const int bestClicks = entry.clickLowerBound;
            const int bv = layouts[entry.id].threeBV;
            if (!distribution.count || bv * distributions.data[distributions.data.size - 1].denominator !=
                    bestClicks * distributions.data[distributions.data.size - 1].numerator) {
                const int divisor = std::gcd(bv, bestClicks);
                distributions.push_back(distribution, {bv / divisor, bestClicks / divisor, winsByExtraClicks.push_back(), 0, 0});
            }
            Result::Ratio &row = distributions.data[distributions.data.size - 1];
            const int actual = wonAt[entry.id];
            if (actual) {
                const int extra = actual - bestClicks;
                assert_(extra >= 0, "策略点击数小于同一雷图的最少点击数");
                while ((int)row.won.count <= extra) winsByExtraClicks.push_back(row.won, 0);
                ++winsByExtraClicks.data[row.won.offset + extra];
            } else if (i < completed) ++row.discarded;
            else ++row.unsearched;
        }
        return distribution;
    }
};

template <int Words, typename Score>
void Strategy::solveScored(const Board::Geometry<Words> &geometry, const BoardState<Words> &root, int spent,
        const vector<LayoutFilter::Layout<Words>> &layouts, const Move &fixed, const vector<int> &requested, const Config &config,
        const std::function<void(const unsigned long long &)> &progress, Result &result) {
    typename Workspace<Words>::template SearchBuffers<Score> &workspace = getWorkspace<Words>().template search<Score>();
    Search<Words, Score> search{geometry, root, layouts, spent, geometry.board.cells - geometry.board.mines, config.queryLimit, progress,
        workspace.boards, workspace.conflicts, workspace.regions, workspace.rank, workspace.rewards, workspace.initial,
        workspace.rootMoves, workspace.completedWins, workspace.exact, workspace.traces, workspace.frames, workspace.plans,
        workspace.planPool, workspace.distances, workspace.regionIds, workspace.regionalDistances, workspace.estimateCache, 0};
    const Scoring::Config scoring{config.mode, config.filter.minThrPPercent};
    search.solve(fixed, requested, scoring, result);
}

Strategy::Result Strategy::solve(const Position::State &position, const DynamicBitset &flags, int spent,
        const Config &config, const std::function<void(const Progress &)> &progress) {
    return solveRoot(position, flags, spent, {}, {}, config, progress);
}

Strategy::Result Strategy::solve(const Position::State &position, const DynamicBitset &flags, int spent, const Move &fixed,
        const Config &config, const std::function<void(const Progress &)> &progress) {
    return solveRoot(position, flags, spent, fixed, {}, config, progress);
}

Strategy::Result Strategy::solve(const Position::State &position, const DynamicBitset &flags, int spent,
        const vector<int> &requested, const Config &config, const std::function<void(const Progress &)> &progress) {
    return solveRoot(position, flags, spent, {}, requested, config, progress);
}

Strategy::Result Strategy::solveRoot(const Position::State &position, const DynamicBitset &flags, int spent, const Move &fixed,
        const vector<int> &requested, const Config &config, const std::function<void(const Progress &)> &progress) {
    const int cells = position.board.cells.rows() * position.board.cells.cols();
    if (cells <= 128) return solveSized<2>(position, flags, spent, fixed, requested, config, progress);
    if (cells <= 256) return solveSized<4>(position, flags, spent, fixed, requested, config, progress);
    assert_(cells <= Board::maxCells, "策略搜索盘面超过 512 格");
    return solveSized<8>(position, flags, spent, fixed, requested, config, progress);
}

template <int Words>
Strategy::Result Strategy::solveSized(const Position::State &position, const DynamicBitset &flags, int spent, const Move &fixed,
        const vector<int> &requested, const Config &config, const std::function<void(const Progress &)> &progress) {
    LayoutFilter::Result<Words> &filtered = getWorkspace<Words>().filtered;
    LayoutFilter::Progress filterProgress{};
    std::function<void(const LayoutFilter::Progress &)> notifyFilter;
    std::function<void(const unsigned long long &)> notifySearch;
    if (progress) {
        notifyFilter = [&](const LayoutFilter::Progress &value) {
            filterProgress = value;
            progress({Progress::Phase::Filtering, value, 0});
        };
        notifySearch = [&](const unsigned long long &queries) { progress({Progress::Phase::Search, filterProgress, queries}); };
    }
    const probability::ObservedBoard::Result &board = position.board;
    LayoutFilter().select(board, position.basic, flags, spent, config.filter, filtered, notifyFilter);
    Result result;
    result.eligible = filtered.layouts.size;
    result.domCalls = filtered.domCalls;
    result.nodes = filtered.nodes;
    if (!filtered.layouts.size) {
        if (!requested.size && fixed.kind != Move::Kind::None) result.evaluations.push_back({fixed});
        return result;
    }

    const Board::Geometry<Words> geometry(board.cells.rows(), board.cells.cols(), board.totalMines);
    BoardState<Words> boardState{};
    flags.forEachSetBit([&](int cell) { boardState.flags.set(cell); });
    probability::ObservedBoard observed;
    for (int cell = 0; cell < geometry.board.cells; ++cell)
        if (observed.isNumber(board.cells[0][cell])) boardState.revealed.set(cell);
    if (config.mode == Scoring::Config::Mode::GoalEff)
        solveScored<Words, Scoring::Score>(geometry, boardState, spent, filtered.layouts, fixed, requested, config, notifySearch, result);
    else solveScored<Words, long double>(geometry, boardState, spent, filtered.layouts, fixed, requested, config, notifySearch, result);
    return result;
}

} // 命名空间 mss::thrp
