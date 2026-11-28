#include "algo/thrp_engine/bruteforce/strategy.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>
#include <numeric>

#include "algo/thrp_engine/move_proof/move_proof.h"
#include "algo/thrp_engine/bruteforce/moves.h"
#include "core/assert.h"

namespace mss {

struct ThrPStrategy::Candidate {
    int id;
    std::int16_t clickLowerBound; // 累计点击数下界，根部和已求出最少点击数的候选取精确值。
    std::int16_t exactAfterMove; // 仅在候选动作尚待查询时使用，-1 表示尚无精确结论。

    Candidate(int id, int clickLowerBound, int exact = -1) : id(id), clickLowerBound(clickLowerBound), exactAfterMove(exact) {}
};

struct ThrPStrategy::Win {
    int id;
    int clicks;
};

struct ThrPStrategy::Answer {
    ThrPMove move;
    long double score;
    span<const Win> wins; // 借用当前帧或精确缓存；调用方在下次递归或缓存扩容前读取。
    bool exact;
    bool reachedUpper;
};

struct ThrPStrategy::Cached {
    long double score;
    vectorPool<Win>::vector wins;

    Answer read(const vectorPool<Win> &traces) const {
        return {{}, score, {wins.count ? traces.data.data + wins.offset : nullptr, (int)wins.count}, true, false};
    }
};

struct ThrPStrategy::Key {
    ThrPCells revealed, flags;
    U128 ids;
    int spent;
    bool operator==(const Key &) const = default;
};

struct ThrPStrategy::Hash {
    std::size_t operator()(const Key &key) const {
        std::uint64_t revealed = key.revealed.word(0) ^ (key.revealed.word(1) * 0x9e3779b97f4a7c15ULL);
        std::uint64_t flags = key.flags.word(0) ^ (key.flags.word(1) * 0xd1b54a32d192ed03ULL);
        if constexpr (ThrPCells::kWordCount == 4) {
            revealed ^= (key.revealed.word(2) * 0xbf58476d1ce4e5b9ULL) ^ (key.revealed.word(3) * 0x94d049bb133111ebULL);
            flags ^= (key.flags.word(2) * 0x94d049bb133111ebULL) ^ (key.flags.word(3) * 0xbf58476d1ce4e5b9ULL);
        }
        return splitmix64(revealed ^ key.ids.lo ^ splitmix64(flags ^ key.ids.hi ^ key.spent));
    }
};

struct ThrPStrategy::Rewards {
    // 危险：solve 按 3BV 填入各行的起点和点击上限，只存门槛内的分值。
    int offsets[ThrPBoard::cells - ThrPBoard::mines + 1];
    int limits[ThrPBoard::cells - ThrPBoard::mines + 1];
    vector<long double> values;
};

// 同一批雷图的预计算结果；boards 和 rank 均按 solve 输入的雷图编号访问。
struct ThrPStrategy::Prepared {
    vector<ThrPStrategyBoard> boards;
    vector<std::uint32_t> conflicts;
    vector<ThrPCells> regions;
    vector<int> rank;
    Rewards rewards;
};

struct ThrPStrategy::Root {
    ThrPView view;
    int spent;
    ThrPMove fixed;

    Root(const ThrPView &view, int spent, const ThrPMove &fixed) : view(view), spent(spent), fixed(fixed) {}
};

struct ThrPStrategy::Expansion {
    struct Query {
        std::size_t limit;
        ThrPObserver<std::size_t> progress;
        bool interrupted;

        Query(std::size_t limit, ThrPObserver<std::size_t> progress) : limit(limit), progress(progress), interrupted(false) {}
    } query;

    std::size_t prefix;
    std::size_t previousPrefix;
    ThrPMove previousMove;
    long double previousScore;
    long double slack;

    Expansion(std::size_t limit, ThrPObserver<std::size_t> progress)
        : query(limit, progress), prefix(1), previousPrefix(0), previousScore(0), slack(0) {}
};

struct ThrPStrategy::Node {
    ThrPView view;
    int paid;
    // 借用根候选或父递归帧的候选切片，只在当前递归调用链有效。
    span<const Candidate> possible;
    int depth;
    long double need;

    Node(const ThrPView &view, int paid, span<const Candidate> possible, int depth, long double need)
        : view(view), paid(paid), possible(possible), depth(depth), need(need) {}
};

struct ThrPStrategy::Workspace {
    static constexpr int cells = ThrPBoard::cells;
    static constexpr int safe = cells - ThrPBoard::mines;

    struct Branch {
        ThrPCells revealed;
        vectorPool<Candidate>::vector possible;
        long double upper;
        long double single;
        long double guaranteed;
        vectorPool<Win>::vector cachedWins;
        bool cached;
    };

    struct Pending {
        std::size_t candidate;
        std::size_t branch;
    };

    struct Action {
        struct Score {
            long double upper;
            long double singleEstimate;
            long double largestBranch;
            long double guaranteed;
            int possibleWins;

            Score() : upper(0), singleEstimate(0), largestBranch(0), guaranteed(0), possibleWins(0) {}
        } score;

        struct Query {
            vectorPool<Pending>::vector pending;
            std::size_t completed;
            bool precise;

            Query(vectorPool<Pending>::vector pending) : pending(pending), completed(0), precise(false) {}
        } query;

        ThrPMove move;
        ThrPCells flags;
        vectorPool<Branch>::vector branches;
        int spent;

        Action(const ThrPMove &move, const ThrPCells &flags, vectorPool<Branch>::vector branches, int spent,
               vectorPool<Pending>::vector pending)
            : query(pending), move(move), flags(flags), branches(branches), spent(spent) {}
    };

    struct Frame {
        ThrPMoves::Result trial;
        vector<int> ids, heap, branchOrder;
        vector<ThrPMove> moves;
        vector<Action> actions;
        vectorPool<Pending> pending;
        vector<ThrPClickQuery::Estimate> estimates;
        vectorPool<Branch> branches;
        vectorPool<Candidate> candidates;
        vector<Win> trialWins, bestWins;
    };

    Prepared prepared;
    vector<Candidate> initial;
    vector<int> position, wonAt;
    vectorPool<Win> traces;
    FlatHashTable<Key, Cached, Hash> exact;
    vector<Win> completedWins;
    ThrPClickQuery::Cache distances;
    // 每步揭开新格或拔去开局已有的旗。成功双击新插的旗在各剩余雷图中都是雷，搜索不会再拔。
    Frame frames[safe + cells + 1];
};

__declspec(noinline) ThrPStrategy::Workspace &ThrPStrategy::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

ThrPMove ThrPStrategy::solve(const vector<ThrPLayout> &layouts, const ThrPView &root, int spent, const ThrPMove &fixed, int minThrPPercent, bool useCeff,
                           std::size_t queryLimit, Result &result, ThrPObserver<std::size_t> progress) {
    constexpr int cells = Workspace::cells, safe = Workspace::safe;
    result.scoreSum = 0;
    result.completed = result.won = result.queries = 0;
    result.exhausted = result.reachedUpperBound = false;
    result.distribution.size = 0;
    result.winsByExtraClicks.data.size = 0;
    if (!layouts.size) return fixed;

    const Root start(root, spent, fixed);
    Workspace &workspace = getWorkspace();
    vector<ThrPStrategyBoard> &boards = workspace.prepared.boards;
    vector<Candidate> &initial = workspace.initial;
    vector<int> &rank = workspace.prepared.rank;
    vectorPool<Win> &traces = workspace.traces;
    FlatHashTable<Key, Cached, Hash> &exact = workspace.exact;
    vector<Win> &completedWins = workspace.completedWins;
    ThrPClickQuery::Cache &distances = workspace.distances;
    Rewards &rewards = workspace.prepared.rewards;
    boards.resize(layouts.size);
    initial.resize(layouts.size);
    rank.resize(layouts.size);
    const ThrPCells *adjacent = ThrPBoard().neighbors();
    for (int i = 0; i < (int)layouts.size; ++i) {
        ThrPStrategyBoard &board = boards[i];
        board.mines = layouts[i].mines;
        board.zeros = {};
        for (int cell = 0; cell < cells; ++cell) {
            const int digit = board.mines.test(cell) ? 9 : (board.mines & adjacent[cell]).popcount();
            board.digits[cell] = digit;
            if (digit == 0) board.zeros.set(cell);
        }
        initial[i] = {i, spent + layouts[i].remaining};
        if ((i & 4095) == 0) progress(0);
    }
    vector<std::uint32_t> &conflicts = workspace.prepared.conflicts;
    vector<ThrPCells> &regions = workspace.prepared.regions;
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
        findRegions(boards, root, regions);
    }
    int entries = 0;
    for (int bv = 0; bv <= safe; ++bv) {
        rewards.offsets[bv] = entries;
        rewards.limits[bv] = 100 * bv / minThrPPercent;
        entries += rewards.limits[bv] + 1;
    }
    rewards.values.resize(entries);
    for (int bv = 0; bv <= safe; ++bv) {
        long double *scores = rewards.values.data + rewards.offsets[bv];
        scores[0] = 0;
        for (int t = 1; t <= rewards.limits[bv]; ++t)
            scores[t] = useCeff ? ceffScore(bv, t) : std::exp2(20.0L * (bv - 2 * t) / t);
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
    completedWins.size = 0;

    constexpr long double eps = std::numeric_limits<long double>::epsilon();
    Expansion expansion(queryLimit, progress);

    expansion.query.progress(0);
    const std::size_t count = initial.size;
    for (;;) {
        const std::size_t before = distances.queries();
        expansion.query.progress(before);
        long double upper = 0;
        for (std::size_t i = 0; i < expansion.prefix; ++i) upper += score(layouts[initial[i].id], initial[i].clickLowerBound, rewards);
        expansion.slack = upper * expansion.prefix * 64 * eps;
        // 扩批后，同一局面、旗位、候选集合和已用点击数的精确策略仍然有效。
        const Answer answer = search(layouts, workspace.prepared, distances, exact, traces, start, expansion,
                                     {start.view, start.spent, {initial.data, (int)expansion.prefix}, 0, 0});
        if (expansion.query.interrupted) break;
        expansion.previousMove = answer.move;
        expansion.previousScore = answer.score;
        result.reachedUpperBound = answer.reachedUpper;
        completedWins.resize(answer.wins.size);
        if (answer.wins.size) std::copy_n(answer.wins.data, answer.wins.size, completedWins.data);
        result.completed = expansion.prefix;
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
    result.exhausted = expansion.query.interrupted;
    result.scoreSum = expansion.previousScore;
    result.won = completedWins.size;
    result.queries = distances.queries();
    result.reachedUpperBound &= !expansion.query.interrupted;
    expansion.query.progress(result.queries);

    summarize(layouts, {initial.data, (int)initial.size}, {completedWins.data, (int)completedWins.size}, result);
    return fixed.kind == ThrPMove::Kind::None ? expansion.previousMove : fixed;
}

long double ThrPStrategy::ceffScore(int threeBV, int total) {
    struct Point {
        int percent;
        long double score;
    };
    // Minesweeper Online 的初级效率系数，表中的百分比分数按小数存储。
    static constexpr Point table[] = {
        {100, 0.0015L}, {105, 0.002L}, {110, 0.003L}, {115, 0.005L}, {120, 0.007L}, {125, 0.01L},
        {130, 0.015L}, {135, 0.02L}, {140, 0.03L}, {145, 0.05L}, {150, 0.07L}, {155, 0.1L},
        {160, 0.15L}, {165, 0.2L}, {170, 0.3L}, {180, 0.5L}, {190, 0.7L}, {200, 1.0L},
        {210, 2.0L}, {220, 5.0L}, {230, 15.0L}, {250, 60.0L}, {270, 300.0L}
    };
    const int scaled = 100 * threeBV;
    if (scaled < table[0].percent * total) return 0.0L;
    // 超过最高档时继续使用最后一段的增长倍率。
    const int last = (int)std::size(table) - 1;
    int upper = 1;
    while (upper < last && scaled > table[upper].percent * total) ++upper;
    const Point &a = table[upper - 1], &b = table[upper];
    if (scaled == b.percent * total) return b.score;
    const long double fraction = (long double)(scaled - a.percent * total) / ((b.percent - a.percent) * total);
    return a.score * std::pow(b.score / a.score, fraction);
}

long double ThrPStrategy::score(const ThrPLayout &layout, int total, const Rewards &rewards) {
    const int bv = layout.threeBV;
    return total <= rewards.limits[bv] ? rewards.values[rewards.offsets[bv] + total] : 0.0L;
}

long double ThrPStrategy::compatibleUpper(span<const Candidate> possible, const vector<ThrPLayout> &layouts, const Rewards &rewards,
                                          const vector<std::uint32_t> &conflicts) {
    std::uint32_t remaining = 0;
    long double byId[32], upper = 0;
    for (Candidate entry : possible) {
        remaining |= std::uint32_t{1} << entry.id;
        byId[entry.id] = score(layouts[entry.id], entry.clickLowerBound, rewards);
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

vectorPool<ThrPStrategy::Win>::vector ThrPStrategy::store(vectorPool<Win> &traces, const vector<Win> &wins) {
    const vectorPool<Win>::vector result{traces.data.size, wins.size};
    traces.data.resize(result.offset + result.count);
    if (wins.size) std::memcpy(traces.data.data + result.offset, wins.data, wins.size * sizeof(Win));
    return result;
}

void ThrPStrategy::findRegions(const vector<ThrPStrategyBoard> &boards, const ThrPView &root, vector<ThrPCells> &regions) {
    constexpr int cells = ThrPBoard::cells;
    const ThrPCells *adjacent = ThrPBoard().neighbors();
    ThrPCells allMines(cells), anyMines, zeros;
    for (std::size_t i = 0; i < boards.size; ++i) {
        const ThrPStrategyBoard &board = boards[i];
        allMines &= board.mines;
        anyMines |= board.mines;
        zeros |= board.zeros;
    }
    const ThrPCells variable = anyMines & ~allMines;
    const ThrPCells covered = ThrPCells(cells) & ~root.revealed;
    ThrPCells links[cells];
    auto join = [&](const ThrPCells &group) { group.forEachSetBit([&](int cell) { links[cell] |= group; }); };
    auto includeCenter = [&](int cell, ThrPCells group) {
        if (covered.test(cell)) group.set(cell);
        join(group);
    };
    // 雷位会改变相邻格的数字，零会继续翻开相邻格。
    ((variable | zeros) & covered).forEachSetBit([&](int cell) { includeCenter(cell, adjacent[cell] & covered); });
    for (int cell = 0; cell < cells; ++cell) {
        const ThrPCells nearby = adjacent[cell] & covered;
        if (nearby.popcount() < 2) continue;
        for (std::size_t i = 0; i < boards.size; ++i) {
            const ThrPStrategyBoard &board = boards[i];
            const int digit = board.digits[cell];
            if (digit == 0 || digit == 9 || (nearby & ~board.mines).popcount() < 2) continue;
            // 只开一格的双击可以改用单开，需共用旗的多格双击必须留在同一区域。
            includeCenter(cell, nearby);
            break;
        }
    }
    ThrPCells pending = covered;
    while ((pending & ~allMines).any()) {
        ThrPCells region, frontier;
        frontier.set((pending & ~allMines).firstSetBit());
        do {
            region |= frontier;
            pending &= ~frontier;
            ThrPCells reached;
            frontier.forEachSetBit([&](int cell) { reached |= links[cell]; });
            frontier = reached & pending;
        } while (frontier.any());
        regions.push_back(region);
    }
}

bool ThrPStrategy::provePair(const vector<ThrPStrategyBoard> &boards, ThrPClickQuery::Cache &distances,
                            const ThrPView &start, int startSpent, Candidate a, Candidate b) {
    constexpr int cells = ThrPBoard::cells, safe = cells - ThrPBoard::mines;
    const ThrPCells *adjacent = ThrPBoard().neighbors();
    ThrPClickQuery query;
    if (!distances.canEstimate(a.id) || !distances.canEstimate(b.id)) return false;
    const ThrPStrategyBoard &boardA = boards[a.id], &boardB = boards[b.id];
    const ThrPCells commonSafe = ThrPCells(cells) & ~(boardA.mines | boardB.mines);
    ThrPView view = start;
    int paid = startSpent;
    while (paid < std::min(a.clickLowerBound, b.clickLowerBound)) {
        const ThrPCells hidden = commonSafe & ~view.revealed;
        const int remainingA = a.clickLowerBound - paid, remainingB = b.clickLowerBound - paid;
        ThrPClickQuery::Estimate choiceA, choiceB;
        query.estimate(distances, a.id, boardA, view, remainingA, false, choiceA);
        query.estimate(distances, b.id, boardB, view, remainingB, false, choiceB);
        ThrPView next;
        int nextPaid = 0, largest = 0;
        const ThrPCells opens = choiceA.opens() & choiceB.opens() & hidden & ~view.flags;
        ThrPCells candidates = opens | (choiceA.chords() & choiceB.chords() & view.revealed);
        while (candidates.any()) {
            const int cell = candidates.firstSetBit();
            candidates.reset(cell);
            ThrPMove move;
            if (hidden.test(cell)) {
                move = {ThrPMove::Kind::Open, cell};
            } else {
                if (!boardA.digits[cell] || (adjacent[cell] & hidden).popcount() < 2) continue;
                const ThrPCells mines = adjacent[cell] & boardA.mines;
                if (mines != (adjacent[cell] & boardB.mines)) continue;
                move = {ThrPMove::Kind::Chord, cell, mines & ~view.flags, adjacent[cell] & view.flags & ~mines};
            }
            const int total = paid + ThrPMoves().clicks(move, view);
            if (total > a.clickLowerBound || total > b.clickLowerBound) continue;
            ThrPCells shownA, shownB;
            if (!ThrPMoves().play(move, view, boardA, shownA) || !ThrPMoves().play(move, view, boardB, shownB)) continue;
            const ThrPCells flags = (view.flags | move.addFlags) & ~move.removeFlags;
            const ThrPCells opened = shownA & ~view.revealed;
            bool different = shownA != shownB;
            opened.forEachSetBit([&](int cell) { different |= boardA.digits[cell] != boardB.digits[cell]; });
            if (different) return true;
            const int count = opened.popcount();
            if (count > largest) {
                largest = count;
                next = {shownA, flags};
                nextPaid = total;
            }
        }
        if (!largest) return false;
        view = next;
        paid = nextPaid;
    }
    return view.revealed.popcount() == safe;
}

ThrPStrategy::Answer ThrPStrategy::search(const vector<ThrPLayout> &layouts, const Prepared &prepared,
                                       ThrPClickQuery::Cache &distances, FlatHashTable<Key, Cached, Hash> &exact,
                                       vectorPool<Win> &traces, const Root &root, Expansion &expansion, const Node &node) {
    using Action = Workspace::Action;
    using Branch = Workspace::Branch;
    using Pending = Workspace::Pending;
    constexpr int cells = Workspace::cells, safe = Workspace::safe;
    constexpr long double eps = std::numeric_limits<long double>::epsilon();
    Workspace &workspace = getWorkspace();
    vector<int> &position = workspace.position;
    position.resize(layouts.size);
    const vector<ThrPStrategyBoard> &boards = prepared.boards;
    const vector<std::uint32_t> &conflicts = prepared.conflicts;
    const vector<int> &rank = prepared.rank;
    const Rewards &rewards = prepared.rewards;
    ThrPClickQuery query;
    auto score = [&](int id, int total) { return this->score(layouts[id], total, rewards); };
    auto sameScore = [&](long double a, long double b) { return std::abs(a - b) <= expansion.slack; };
    auto improves = [&](long double a, std::size_t aw, long double b, std::size_t bw) {
        if (a == (long double)aw && b == (long double)bw) return aw > bw;
        return a > b + 32 * eps * std::max(aw, bw) * std::max(a, b);
    };

    const bool atRoot = node.depth == 0;
    Workspace::Frame &frame = workspace.frames[node.depth];
    vector<Win> &trialWins = frame.trialWins, &bestWins = frame.bestWins;
    const Answer none{{}, 0, {}, true, false};
    if (!node.possible.size) return none;
    if (node.view.revealed.popcount() == safe || (!atRoot && node.possible.size == 1)) {
        bestWins.size = 0;
        long double upper = 0;
        for (Candidate entry : node.possible) {
            bestWins.push_back({entry.id, entry.clickLowerBound});
            upper += score(entry.id, entry.clickLowerBound);
        }
        return {{}, upper, {bestWins.data, (int)bestWins.size}, true, true};
    }

    long double nodeUpper = 0, extraUpper = 0, guarantee = atRoot ? expansion.previousScore : 0;
    U128Hasher identities;
    int old = 0;
    for (Candidate entry : node.possible) {
        const long double upper = score(entry.id, entry.clickLowerBound);
        nodeUpper += upper;
        guarantee = std::max(guarantee, upper);
        if (rank[entry.id] < (int)expansion.previousPrefix) ++old;
        else extraUpper += upper;
    }
    if (conflicts.size && node.possible.size > 1) nodeUpper = compatibleUpper(node.possible, layouts, rewards, conflicts);
    // group 和后续筛选都保持组内输入顺序，上一批的候选恰好是当前组的前 old 项。
    for (int i = 0; i < old; ++i) identities.mix(node.possible[i].id);
    const Key older{node.view.revealed, node.view.flags, identities.finalize(), node.paid};
    for (int i = old; i < node.possible.size; ++i) identities.mix(node.possible[i].id);
    const Key key{node.view.revealed, node.view.flags, identities.finalize(), node.paid};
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
                const long double aScore = score(a.id, a.clickLowerBound), bScore = score(b.id, b.clickLowerBound);
                const Candidate best = aScore >= bScore ? a : b;
                bestWins.size = 0;
                bestWins.push_back({best.id, best.clickLowerBound});
                const long double achieved = std::max(aScore, bScore);
                exact.emplace(key, {achieved, store(traces, bestWins)});
                return {{}, achieved, {bestWins.data, (int)bestWins.size}, true, true};
            }
        }
        if (node.possible.size == 2 && provePair(boards, distances, node.view, node.paid, node.possible[0], node.possible[1])) {
            bestWins.size = 0;
            for (Candidate entry : node.possible) bestWins.push_back({entry.id, entry.clickLowerBound});
            exact.emplace(key, {nodeUpper, store(traces, bestWins)});
            return {{}, nodeUpper, {bestWins.data, (int)bestWins.size}, true, true};
        }
    }

    ThrPMove forced = atRoot ? root.fixed : ThrPMove{};
    ThrPCells decisions;
    if (!atRoot) {
        ThrPMoveProof::Facts facts{ThrPCells(cells), ThrPCells(cells), {}};
        for (Candidate entry : node.possible) {
            facts.mines &= boards[entry.id].mines;
            facts.safe &= ~boards[entry.id].mines;
            facts.possibleZeros |= boards[entry.id].zeros;
        }
        forced = ThrPMoveProof().prove(node.view, boards[node.possible[0].id].digits, facts);
        if (forced.kind == ThrPMove::Kind::None) {
            const ThrPCells variable = ThrPCells(cells) & ~(facts.mines | facts.safe);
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
    else ThrPMoves().moves(node.view, boards, {ids.data, (int)ids.size}, atRoot, moves);
    if (decisions.any()) {
        // 独立区域的雷位已知时，可以留到分清雷图后按最少余击完成。
        const ThrPCells *adjacent = ThrPBoard().neighbors();
        const ThrPCells hidden = decisions & ~node.view.revealed;
        std::size_t kept = 0;
        for (std::size_t i = 0; i < moves.size; ++i) {
            const ThrPMove move = moves[i];
            const bool relevant = decisions.test(move.cell) || (move.kind == ThrPMove::Kind::Chord && (adjacent[move.cell] & hidden).any());
            if (relevant) moves[kept++] = move;
        }
        if (kept) moves.size = kept;
    }
    vector<ThrPClickQuery::Estimate> &estimates = frame.estimates;
    if (!proved) {
        estimates.resize(node.possible.size);
        for (int i = 0; i < node.possible.size; ++i) {
            const Candidate entry = node.possible[i];
            // 根最优方案的下界最多比根最少总点击多一击。
            const bool skipRootOptimum = entry.clickLowerBound > root.spent + layouts[entry.id].remaining;
            query.estimate(distances, entry.id, boards[entry.id], node.view, entry.clickLowerBound - node.paid, skipRootOptimum, estimates[i]);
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
        const int total = node.paid + ThrPMoves().clicks(move, node.view);
        if (total > rewards.limits[safe]) continue;
        const bool opensCenter = move.kind == ThrPMove::Kind::Open
            || (move.kind == ThrPMove::Kind::Chord && !node.view.revealed.test(move.cell));
        ThrPMoves::Result &trial = frame.trial;
        const int targets = ThrPMoves().group(move, node.view, boards, {ids.data, (int)ids.size}, trial);
        // 点击方案表只记录直接揭开至少两个邻格的双击。
        const bool useEstimate = !proved && (move.kind != ThrPMove::Kind::Chord || targets - opensCenter >= 2);
        Action action(move, trial.flags, branches.push_back(), total, pending.push_back());
        for (std::size_t g = 0; g < trial.groups.size; ++g) {
            const ThrPMoves::Group &group = trial.groups[g];
            Branch branch{group.revealed, candidates.push_back(), 0, 0, 0, {}, false};
            const int minFinal = total + (group.revealed.popcount() != safe);
            U128Hasher branchIds;
            for (int id : trial.layouts.span(group.layouts)) {
                const int index = position[id];
                const int lowerBound = node.possible[index].clickLowerBound;
                int minimum = std::max(lowerBound, minFinal);
                int known = -1;
                if (useEstimate) {
                    const ThrPClickQuery::Bound bound = query.bound(estimates[index], move, opensCenter,
                                                                  lowerBound - node.paid, root.spent + layouts[id].remaining - node.paid);
                    minimum = std::max(minimum, node.paid + bound.clicks);
                    if (bound.exact) known = minimum - total;
                }
                const long double upper = score(id, minimum);
                if (!upper) continue;
                candidates.push_back(branch.possible, {id, minimum, known});
                branchIds.mix(id);
                branch.upper += upper;
                branch.single = std::max(branch.single, upper);
            }
            if (!branch.possible.count) continue;
            if (conflicts.size && branch.possible.count > 1)
                branch.upper = compatibleUpper({candidates.data.data + branch.possible.offset, (int)branch.possible.count}, layouts, rewards, conflicts);
            const Cached *known = exact.find({group.revealed, trial.flags, branchIds.finalize(), total});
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
    long double best = 0;
    ThrPMove bestMove;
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
        if (bestWins.size && !improves(action.score.upper, action.score.possibleWins, best, bestWins.size)) continue;

        if (!action.query.precise) {
            const Pending item = pending.data[action.query.pending.offset + action.query.completed++];
            Candidate &entry = candidates.data[item.candidate];
            Branch &branch = branches.data[item.branch];
            const ThrPView state{branch.revealed, action.flags};
            const ThrPLayout &layout = layouts[entry.id];
            const int limit = rewards.limits[layout.threeBV];
            const int budget = limit - action.spent;
            const std::size_t before = distances.queries();
            const int remaining = query.minimum(distances, entry.id, boards[entry.id], {state, budget, entry.exactAfterMove, expansion.query.limit},
                                                 {root.view, layout.remaining, limit - root.spent, {prepared.regions.data, (int)prepared.regions.size}});
            if (remaining == ThrPClickQuery::limitReached) {
                expansion.query.interrupted = true;
                return none;
            }
            if (distances.queries() != before && !(distances.queries() & 255)) expansion.query.progress(distances.queries());
            const int final = remaining < 0 ? limit + 1 : action.spent + remaining;
            const long double bound = score(entry.id, final);
            long double difference = bound - score(entry.id, entry.clickLowerBound);
            entry.clickLowerBound = final;
            action.score.possibleWins -= !bound;
            if (conflicts.size && branch.possible.count > 1) {
                const long double upper = compatibleUpper({candidates.data.data + branch.possible.offset, (int)branch.possible.count}, layouts, rewards, conflicts);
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
                    || (bestWins.size && !improves(action.score.upper, action.score.possibleWins, best, bestWins.size))) {
                anySkipped |= action.score.upper + expansion.slack < node.need;
                continue;
            }

            branch.single = 0;
            for (Candidate value : candidates.span(branch.possible)) branch.single = std::max(branch.single, score(value.id, value.clickLowerBound));
            action.score.singleEstimate = action.score.largestBranch = 0;
            for (const Branch &group : branches.span(action.branches)) {
                action.score.singleEstimate += group.single;
                action.score.largestBranch = std::max(action.score.largestBranch, group.upper);
            }
            if (action.query.completed == action.query.pending.count) {
                for (Branch &group : branches.span(action.branches)) {
                    std::size_t kept = 0;
                    for (Candidate value : candidates.span(group.possible))
                        if (score(value.id, value.clickLowerBound)) candidates.data[group.possible.offset + kept++] = value;
                    group.possible.count = kept;
                }
                action.query.precise = true;
            }
            heap.push_back(index);
            std::push_heap(heap.data, heap.data + heap.size, worse);
            continue;
        }
        if (!improves(action.score.upper, action.score.possibleWins, best, bestWins.size) && bestWins.size) continue;

        vector<int> &branchOrder = frame.branchOrder;
        branchOrder.size = 0;
        for (std::size_t g = action.branches.offset; g < action.branches.offset + action.branches.count; ++g)
            if (branches.data[g].possible.count) branchOrder.push_back(g);
        std::sort(branchOrder.data, branchOrder.data + branchOrder.size, [&](int a, int b) {
            const Branch &x = branches.data[a], &y = branches.data[b];
            return x.upper != y.upper ? x.upper > y.upper : a < b;
        });

        trialWins.size = 0;
        long double actual = 0, left = action.score.upper;
        bool complete = true;
        for (std::size_t g = 0; g < branchOrder.size; ++g) {
            const Branch &branch = branches.data[branchOrder[g]];
            left -= branch.upper;
            const long double target = std::max(0.0L, std::max({best, node.need, guarantee}) - actual - left - 2 * expansion.slack);
            const Answer answer = branch.cached ? Cached{branch.upper, branch.cachedWins}.read(traces)
                : search(layouts, prepared, distances, exact, traces, root, expansion,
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

void ThrPStrategy::summarize(const vector<ThrPLayout> &layouts, span<const Candidate> initial, span<const Win> wins, Result &result) {
    Workspace &workspace = getWorkspace();
    const std::size_t count = initial.size;
    vector<int> &wonAt = workspace.wonAt;
    wonAt.resize(count);
    std::fill_n(wonAt.data, count, 0);
    for (const Win &win : wins) wonAt[win.id] = win.clicks;
    vector<Result::Ratio> &distribution = result.distribution;
    vectorPool<int> &winsByExtraClicks = result.winsByExtraClicks;
    // initial 已按逐盘最高 ThrP 排序，相同 ThrP 的摆法连续。
    Result::Ratio *row = nullptr;
    for (std::size_t i = 0; i < count; ++i) {
        const Candidate entry = initial[i];
        const int bestClicks = entry.clickLowerBound;
        const int bv = layouts[entry.id].threeBV;
        if (!row || bv * row->denominator != bestClicks * row->numerator) {
            const int divisor = std::gcd(bv, bestClicks);
            distribution.push_back({bv / divisor, bestClicks / divisor, winsByExtraClicks.push_back(), 0, 0});
            row = &distribution[distribution.size - 1];
        }
        const int actual = wonAt[entry.id];
        if (actual) {
            const int extra = actual - bestClicks;
            assert_(extra >= 0, "策略点击数小于同一雷图的最少点击数");
            while ((int)row->won.count <= extra) winsByExtraClicks.push_back(row->won, 0);
            ++winsByExtraClicks.data[row->won.offset + extra];
        } else if (i < result.completed) ++row->discarded;
        else ++row->unsearched;
    }
}

} // 命名空间 mss
