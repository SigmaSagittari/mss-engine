#include "algo/thrp_engine/bruteforce/bruteforce.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <compare>
#include <limits>

#include "algo/zini_engine/base/click_plans.h"
#include "algo/zini_engine/base/three_bv.h"
#include "algo/thrp_engine/bruteforce/plan_table.h"
#include "algo/zini_engine/dom/dom_solver.h"
#include "algo/thrp_engine/bruteforce/endgame_filter.h"
#include "algo/thrp_engine/move_proof/move_proof.h"
#include "core/assert.h"
#include "core/compiler.h"
#include "core/datastructure/flat_hashtable.h"

namespace mss::thrp {

struct BruteForce::Fixed {
    std::uint64_t lo, hi;

    Fixed(std::uint64_t n = 0) : lo(n), hi(0) {}
    bool operator==(const Fixed &) const = default;
    std::strong_ordering operator<=>(Fixed x) const {
        return hi == x.hi ? lo <=> x.lo : hi <=> x.hi;
    }
    Fixed &operator+=(Fixed x) {
        lo += x.lo;
        hi += x.hi + (lo < x.lo);
        return *this;
    }
    Fixed &operator-=(Fixed x) {
        hi -= x.hi + (lo < x.lo);
        lo -= x.lo;
        return *this;
    }
    long double value(int shift) const { return std::ldexp(std::ldexp((long double)hi, 64) + lo, -shift); }
    Fixed operator+(Fixed x) const { return x += *this; }
    Fixed operator-(Fixed x) const {
        Fixed result = *this;
        return result -= x;
    }
};

struct BruteForce::Workspace {
    struct Layout {
        vectorPool<signed char>::vector digits; // 负值为雷，其余为邻雷数。
        int threeBV, minimum, budget, rank;
        zini::Ratio ratio;
        vectorPool<int>::vector conflicts;
    };

    struct Distance {
        int clicks; // 余击。非精确时表示已排除的最大余击预算。
        bool exact;
    };
    struct Case {
        int id, minimum;
        Fixed upper;
        U128 observation;
        bool exact, cached, uncharged;
        int answer; // 仅 cached 时有效，指向整个观测组的答案。
    };
    struct Branch {
        mss::size_t first;
        int count;
        Fixed upper;
    };
    struct Candidate {
        zini::ClickPlans::Plan plan;
        bool combined, postpone;
        vectorPool<int>::vector opens, flags;
    };
    vector<Candidate> candidates;
    vectorPool<int> cells;
    struct Action {
        zini::ClickPlans::Plan plan;
        vectorPool<Case>::vector children;
        Fixed upper, guaranteed;
        Fixed singleEstimate, largestBranch;
        int possible, pending, checked;
        bool preferred, combined, forced;
        bool operator<(const Action &b) const {
            if (upper != b.upper) return upper < b.upper;
            if (preferred != b.preferred) return b.preferred;
            if ((pending < 0) != (b.pending < 0)) return pending >= 0;
            if (singleEstimate != b.singleEstimate) return singleEstimate < b.singleEstimate;
            if (largestBranch != b.largestBranch) return largestBranch > b.largestBranch;
            return plan.move > b.plan.move;
        }
    };
    struct Win {
        int id, clicks;
    };
    struct Answer {
        Fixed score;
        vectorPool<Win>::vector wins;
    };
    // 每层动作共享观测池，子层回退时归还池尾。
    struct Frame {
        enum class Phase { Generate, Choose, Branch, Done };
        Phase phase;
        bool anySkipped, tiedWins;
        vectorPool<Branch>::vector branches;
        vectorPool<Case>::vector cases, children;
        vectorPool<Action>::vector actions;
        int cursor, maxWins, index;
        Fixed upper, possible, need, guaranteed;
        Answer best, trial;
        zini::Move selected;
        U128 key;
    };
    struct Change {
        vectorPool<int>::vector opened;
        std::uint8_t fresh;
        U128 observation;
    };
    Grid<char> mines;
    zini::ClickPlans::Frontier frontier;
    DynamicBitset certain, safe, zeros;
    DynamicBitset requested, skip, common;
    vector<zini::Move> expanded;
    vector<int> masks;
    struct Quote {
        int offset;
        bool saved;
    };
    vector<PlanTable::Cost> costs;
    vector<Quote> quotes;
    vector<int> partner;
    vector<int> wonAt;
    EndgameFilter::Result filtered;
};

struct BruteForce::Pool::Search {
    Config config;
    zini::Topology topology;
    // 仅使用观测、开击数和已付旗位。实旗保持根局面，用于生成可直接回放的根招。
    Position::State state;
    DynamicBitset revealed;
    vector<int> rootHidden;
    PlanTable::Pool plans;
    vector<PlanTable::Result> tables;
    DynamicBitset rootFlags;
    int rootPaid;
    FlatHashTable<U128, int, U128Hash> priceIndex;
    vector<PlanTable::Cost> prices;
    FlatHashTable<unsigned long long, Fixed> rewards;
    int hiddenSafe;
    vectorPool<signed char> digits;
    vector<Workspace::Layout> layouts;
    vector<int> order;
    vectorPool<int> conflicts;
    vector<zini::ClickPlans::Plan> roots;
    FlatHashTable<U128, Workspace::Distance, U128Hash> distance;
    FlatHashTable<U128, int, U128Hash> strategies;
    vector<Workspace::Answer> answers;
    vectorPool<Workspace::Win> traces;

    vector<Workspace::Frame> stack;
    vector<Workspace::Change> changes;
    vectorPool<int> opened;
    vectorPool<Workspace::Case> cases;
    vectorPool<Workspace::Branch> branches;
    vectorPool<Workspace::Action> actions;
    vectorPool<Workspace::Win> wins;
    Result published, batch;
    int prefix, root, old, linked;
    zini::Move firstMove, previousMove;
    Fixed recommendedScore;
    int shift;
    bool running, specified, sharedQuery;

    // 按首次查询的雷图与观测组合计费，已证余击与实际求解共用额度。
    bool charge(unsigned long long &remaining) {
        if (!remaining) return false;
        --remaining;
        ++published.queries;
        return true;
    }

    void enableTables() {
        while (tables.size < prefix) tables.push_back({});
    }

    Search(const Position::State &position, const Config &config)
        : config(config), state(position.board), rootPaid(position.clicks()), hiddenSafe(0), prefix(1),
          root(0), old(0), linked(0), recommendedScore(0), shift(0), running(false), specified(false), sharedQuery(false) {
        const Grid<probability::ObservedBoard::CellState> &cells = state.board.cells;
        topology.reset(cells.rows(), cells.cols());
        state.opens = position.opens;
        state.flags = position.flags;
        state.usedFlags = position.usedFlags;
        rootFlags = position.usedFlags;
        revealed.resize(topology.cellCount());
        for (int i = 0; i < topology.cellCount(); ++i)
            if (probability::ObservedBoard().isNumber(cells[0][i])) revealed.set(i);
            else rootHidden.push_back(i);
        hiddenSafe = rootHidden.size - state.board.totalMines;
    }
};

MSS_NOINLINE BruteForce::Workspace &BruteForce::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

BruteForce::Pool::~Pool() { clear(); }
void BruteForce::Pool::clear() {
    delete search;
    search = nullptr;
    scoring = {};
    minThrP = {};
    totalLayouts = rootDomCalls = 0;
}
bool BruteForce::Pool::searching() const { return search && search->running; }

void BruteForce::retain(Pool::Search &s, const Grid<char> &mines, int bv, int minimum, int budget) {
    vectorPool<signed char>::vector digits = s.digits.push_back();
    digits.count = s.topology.cellCount();
    s.digits.data.resize(digits.offset + digits.count);
    signed char *values = s.digits.data.data + digits.offset;
    std::fill_n(values, digits.count, 0);
    for (int cell = 0; cell < digits.count; ++cell)
        if (mines[0][cell]) {
            values[cell] = -9;
            for (int next : s.topology.adjacent(cell))
                ++values[next];
        }
    s.order.push_back(s.layouts.size);
    s.layouts.push_back({digits, bv, minimum, budget, 0, minimum ? zini::Ratio(bv, minimum) : zini::Ratio(1, 0), {}});
}

bool BruteForce::collect(Pool &pool, Position::State &position, Position::Pool &positions, const Config &config, Result &result) {
    Workspace &workspace = getWorkspace();
    Grid<char> &mines = workspace.mines;
    const int rows = position.board.cells.rows(), cols = position.board.cells.cols();
    EndgameFilter::Result &filtered = workspace.filtered;
    const Cancellation::Check check;
    auto accept = [&](int bv, int minimum, int budget) {
        if (config.scoring.mode == zini::Scoring::Config::Mode::ZiniMatch) {
            ++result.rootDomCalls;
            if (zini::Dom().minimum(mines, minimum) != minimum) return;
            budget = minimum;
        }
        if (!pool.search) pool.search = new Pool::Search(position, config);
        retain(*pool.search, mines, bv, minimum, budget);
    };
    bool fallback = !config.jointMemoryBytes;
    if (!fallback) {
        using Status = EndgameFilter::Status;
        const Status status = EndgameFilter().filter(position, positions, config.minThrP, config.jointMemoryBytes, filtered);
        if (status == Status::Cancelled) return false;
        fallback = status == Status::MemoryLimit;
    }
    if (fallback) {
        if (!check.running()) return false;
        mines.resize(rows, cols, 0);
        const Position::ProbabilityResult probability = Position().analyzeProbability(position, positions);
        for (int i = 0; i < rows * cols; ++i)
            if (position.basic.marks[0][i] == probability::Basic::Mark::F) mines[0][i] = 1;
        Position().mineCells(position, probability, positions.probabilities, [&](int cell) { mines[0][cell] = 1; });
        return Position().enumerate(position, positions, std::numeric_limits<int>::max(), [&](const vector<int> &placed) {
            for (int i = 0; i < placed.size; ++i)
                mines[0][placed[i]] = 1;
            const int bv = zini::ThreeBV().threeBV(mines);
            const int budget = zini::Scoring().budget(bv, config.minThrP);
            ++result.rootDomCalls;
            const int minimum = zini::Dom().minimum(mines, position, budget);
            if (minimum >= 0) accept(bv, minimum, budget);
            for (int i = 0; i < placed.size; ++i)
                mines[0][placed[i]] = 0;
        });
    }
    if (!filtered.layouts.size) return true;
    mines.resize(rows, cols, 0);
    for (int i = 0; i < filtered.layouts.size; ++i) {
        if (!(i & 15) && !check.running()) {
            filtered.layouts.release();
            filtered.mines.data.release();
            return false;
        }
        const EndgameFilter::Result::Layout &layout = filtered.layouts[i];
        for (int cell : filtered.mines.span(layout.mines))
            mines[0][cell] = 1;
        accept(layout.threeBV, layout.clicks, zini::Scoring().budget(layout.threeBV, config.minThrP));
        for (int cell : filtered.mines.span(layout.mines))
            mines[0][cell] = 0;
    }
    filtered.layouts.release();
    filtered.mines.data.release();
    return true;
}

bool BruteForce::start(Position::State &position, Position::Pool &positions, const vector<int> &requested, const Config &config,
                       Pool &pool, Result &result) {
    if (!initialize(position, positions, config, pool, result)) return false;
    if (!requested.size || !pool.search) return true;
    Pool::Search &s = *pool.search;
    Workspace &workspace = getWorkspace();
    DynamicBitset &targets = workspace.requested;
    targets.resize(s.topology.cellCount());
    targets.clear();
    for (int cellIndex = 0; cellIndex < requested.size; ++cellIndex) {
        int cell = requested[cellIndex];
        assert_(cell >= 0 && cell < targets.size() && !targets.test(cell), "指定格须在盘内且互异");
        targets.set(cell);
    }
    vector<zini::Move> &expanded = workspace.expanded;
    expanded.clear();
    generate<false>(nullptr, s);
    startMoves(s, {expanded.data, (int)expanded.size});
    return true;
}

bool BruteForce::startMoves(Position::State &position, Position::Pool &positions, span<const zini::Move> requested,
                            const Config &config, Pool &pool, Result &result) {
    if (!initialize(position, positions, config, pool, result)) return false;
    if (!requested.size || !pool.search) return true;
    startMoves(*pool.search, requested);
    return true;
}

void BruteForce::startMoves(Pool::Search &s, span<const zini::Move> requested) {
    s.specified = true;
    for (const zini::Move &move : requested)
        s.roots.push_back(zini::ClickPlans().plan(s.topology, s.revealed, s.state.flags, move));
}

bool BruteForce::initialize(Position::State &position, Position::Pool &positions, const Config &config, Pool &pool, Result &result) {
    pool.clear();
    result = Result{};
    result.scoring = pool.scoring = config.scoring;
    result.minThrP = pool.minThrP = config.minThrP;
    long double ways = std::round(Position().countWays(position, positions));
    assert_(config.minThrP.denominator > 0 && config.jointLimit >= 0, "暴力筛选门槛或上限无效");
    if (!ways) return true;
    if (ways > config.jointLimit) return false;
    if (!collect(pool, position, positions, config, result)) {
        pool.clear();
        return false;
    }
    result.totalLayouts = (unsigned long long)ways;
    if (!pool.search) {
        pool.totalLayouts = result.totalLayouts;
        pool.rootDomCalls = result.rootDomCalls;
        return true;
    }
    Pool::Search &s = *pool.search;
    s.published = result;
    s.published.eligibleLayouts = s.layouts.size;
    std::sort(s.order.data, s.order.data + s.order.size, [&](int a, int b) {
        zini::Ratio x = s.layouts[a].ratio, y = s.layouts[b].ratio;
        return x == y ? a < b : x > y;
    });
    for (int i = 0; i < s.order.size; ++i)
        s.layouts[s.order[i]].rank = i;
    if (!config.scoring.probability()) {
        long double maximum = 0;
        for (int i = 0; i < s.order.size; ++i) {
            const Workspace::Layout &layout = s.layouts[s.order[i]];
            if (!layout.minimum) continue;
            zini::Scoring::Board board{s.topology.rows(), s.topology.cols(), s.state.board.totalMines, layout.threeBV};
            maximum = zini::Scoring().score(config.scoring, board, layout.minimum);
            break;
        }
        if (maximum > 0) {
            assert_(std::isfinite(maximum), "单图分数超出范围");
            // 全部雷图共用同一尺度，留一位容纳舍入进位。
            s.shift = 126 - (int)std::bit_width((unsigned)(s.layouts.size - 1)) - std::ilogb(maximum);
        }
    }
    s.running = true;
    s.published.completion = Result::Completion::Partial;
    result = s.published;
    return true;
}

// 只有直接揭开的格全部安全，该图才会进入下一次决策。
template <class Plan>
bool BruteForce::survives(const Pool::Search &s, const Plan &plan, int id) {
    const signed char *digits = s.digits.data.data + s.layouts[id].digits.offset;
    if (plan.move.kind == zini::Move::Kind::Open) return digits[plan.move.cell] >= 0;
    int bit = 1;
    for (int cell : s.topology.adjacent(plan.move.cell)) {
        if ((plan.opened & bit) && digits[cell] < 0) return false;
        bit <<= 1;
    }
    return true;
}

template <bool Cancellable>
void BruteForce::generate(Cancellation *task, Pool::Search &s) {
    using Action = Workspace::Action;
    const bool specified = !s.stack.size;
    Workspace &workspace = getWorkspace();
    zini::ClickPlans::Frontier &frontier = workspace.frontier;
    frontier.hidden.resize(s.topology.cellCount());
    frontier.hidden.setAll();
    frontier.hidden.andNot(s.revealed);
    frontier.centers.resize(s.topology.cellCount());
    frontier.centers.clear();
    DynamicBitset &skip = workspace.skip;
    skip.resize(s.topology.cellCount());
    skip.clear();
    vector<zini::Move> &expanded = workspace.expanded;
    const DynamicBitset &targets = workspace.requested;
    vector<int> &masks = workspace.masks;
    const bool continuation = s.stack.size > 1;
    if (continuation || (!specified && s.prefix == 1)) {
        DynamicBitset &certain = workspace.certain, &safeCells = workspace.safe, &zeros = workspace.zeros;
        Workspace::Frame &f = s.stack[s.stack.size - 1];
        int count = s.topology.cellCount();
        certain.resize(count);
        safeCells.resize(count);
        zeros.resize(count);
        certain.clear();
        safeCells.clear();
        zeros.clear();
        frontier.hidden.forEachSetBit([&](int cell) {
            bool mine = true, safe = true;
            for (const Workspace::Case &entry : s.cases.span(f.cases)) {
                int d = s.digits.data[s.layouts[entry.id].digits.offset + cell];
                mine &= d < 0;
                safe &= d >= 0;
                if (!d) zeros.set(cell);
            }
            if (mine) certain.set(cell);
            if (safe) safeCells.set(cell);
        });
        // 已知单图最优击数时只需还原首招，无需对各候选重复求余击。
        if (!continuation) {
            const Workspace::Case &entry = s.cases.span(f.cases)[0];
            if (entry.minimum == s.rootPaid + s.hiddenSafe)
                f.selected = zini::ClickPlans().open(safeCells.firstSetBit()).move;
            else if (!MoveProof().localCheck(s.state, frontier.hidden, certain, safeCells, zeros, f.selected)) {
                f.selected = zini::Dom().first(s.state, certain, entry.minimum);
                if constexpr (Cancellable)
                    if (task->cancelled()) {
                        f.phase = Workspace::Frame::Phase::Generate;
                        return;
                    }
            }
            s.firstMove = f.selected;
            f.best.score = entry.upper;
            s.wins.push_back(f.best.wins, {entry.id, entry.minimum});
            f.phase = Workspace::Frame::Phase::Done;
            return;
        }
        skip |= certain;
        zini::Move m;
        if (safeCells.any() && MoveProof().localCheck(s.state, frontier.hidden, certain, safeCells, zeros, m)) {
            Action action{};
            action.forced = true;
            if (m.kind == zini::Move::Kind::Open)
                action.plan = zini::ClickPlans().open(m.cell);
            else {
                int mask = 0, bit = 1;
                for (int n : s.topology.adjacent(m.cell)) {
                    if (certain.test(n)) mask |= bit;
                    bit <<= 1;
                }
                frontier.centers.set(m.cell);
                action.plan = zini::ClickPlans().chord(s.topology, frontier, s.state.usedFlags, m.cell, mask);
            }
            s.actions.push_back(f.actions, action);
            group<Cancellable>(task, s);
            return;
        }
    }
    // 已揭数字的未揭安全邻格数在各图中相同。只从一张图的安全格找可双击中心。
    int sampleId = specified ? 0 : s.cases.span(s.stack[s.stack.size - 1].cases)[0].id;
    const signed char *sample = s.digits.data.data + s.layouts[sampleId].digits.offset;
    DynamicBitset &near = workspace.common;
    near.resize(s.topology.cellCount());
    near.clear();
    frontier.hidden.forEachSetBit([&](int c) {
        if (sample[c] < 0) return;
        for (int n : s.topology.adjacent(c))
            if (s.revealed.test(n)) {
                if (!continuation || near.test(n)) frontier.centers.set(n);
                else near.set(n);
            }
    });
    vector<Workspace::Candidate> &moves = workspace.candidates;
    vectorPool<int> &cells = workspace.cells;
    moves.clear();
    cells.data.clear();
    auto add = [&](zini::ClickPlans::Plan plan, bool combined) {
        Workspace::Candidate c{plan, combined, false, cells.push_back(), {}};
        if (continuation) {
            if (combined || plan.move.kind == zini::Move::Kind::Open) cells.push_back(c.opens, plan.move.cell);
            if (plan.move.kind == zini::Move::Kind::Chord) {
                int bit = 1;
                for (int x : s.topology.adjacent(plan.move.cell)) {
                    if (plan.opened & bit) {
                        cells.push_back(c.opens, x);
                        if (!combined && !plan.move.addFlags && !plan.move.removeFlags) skip.set(x);
                    }
                    bit <<= 1;
                }
                c.flags = cells.push_back();
                bit = 1;
                for (int x : s.topology.adjacent(plan.move.cell)) {
                    if (plan.move.addFlags & bit) cells.push_back(c.flags, x);
                    bit <<= 1;
                }
            }
        }
        moves.push_back(c);
    };
    if (specified) frontier.centers &= targets;
    auto chords = [&](int center, int digit, bool combined) {
        int hidden = 0, flagged = 0, bit = 1;
        for (int c : s.topology.adjacent(center)) {
            if (frontier.hidden.test(c)) hidden |= bit;
            if (specified && s.state.flags.test(c)) flagged |= bit;
            bit <<= 1;
        }
        int opened = CountBits()(hidden) - digit;
        // 单目标双击和单开得到相同观测，提前付旗不会更省。指定根招仍逐一评估。
        if (opened <= 0 || (!specified && opened == 1)) return;
        masks.clear();
        auto collectMask = [&](int id) {
            const signed char *digits = s.digits.data.data + s.layouts[id].digits.offset;
            int mask = 0, bit = 1;
            for (int c : s.topology.adjacent(center)) {
                if (digits[c] < 0) mask |= bit;
                bit <<= 1;
            }
            for (int i = 0; i < masks.size; ++i)
                if (masks[i] == mask) return;
            masks.push_back(mask);
        };
        if (specified) {
            for (int i = 0; i < s.layouts.size; ++i)
                collectMask(i);
            for (int i = 0; i < masks.size; ++i)
                expanded.push_back(zini::ClickPlans().chordMove(center, masks[i], flagged));
            return;
        }
        for (const Workspace::Case &entry : s.cases.span(s.stack[s.stack.size - 1].cases))
            collectMask(entry.id);
        for (int i = 0; i < masks.size; ++i)
            add(zini::ClickPlans().chord(s.topology, frontier, continuation ? s.state.usedFlags : s.state.flags, center, masks[i]),
                combined);
    };
    frontier.centers.forEachSetBit([&](int c) { chords(c, (int)s.state.board.cells[0][c], false); });
    frontier.hidden.forEachSetBit([&](int cell) {
        if (specified) {
            if (targets.test(cell)) expanded.push_back({zini::Move::Kind::Open, cell, 0, 0});
            return;
        }
        if (skip.test(cell)) return;
        int digit = -1;
        for (const Workspace::Case &e : s.cases.span(s.stack[s.stack.size - 1].cases)) {
            int x = s.digits.data[s.layouts[e.id].digits.offset + cell];
            if (x < 0) continue;
            digit = x;
            break;
        }
        if (digit < 0) return;
        // 数字固定的非零单开不能拆分观测，仅需考虑立即使用它作双击中心。
        if (continuation && digit && same(s, cell, digit)) {
            frontier.centers.set(cell);
            chords(cell, digit, true);
            return;
        }
        add(zini::ClickPlans().open(cell), false);
    });
    if (specified) return;
    if (continuation) reduce(s);
    Workspace::Frame &f = s.stack[s.stack.size - 1];
    for (int i = 0; i < moves.size; ++i) {
        const Workspace::Candidate &c = moves[i];
        if (c.plan.move.kind == zini::Move::Kind::Open && skip.test(c.plan.move.cell)) continue;
        Action a{};
        a.plan = c.plan;
        a.combined = c.combined;
        a.preferred = !continuation && a.plan.move == s.previousMove;
        s.actions.push_back(f.actions, a);
        group<Cancellable>(task, s);
        if (f.phase == Workspace::Frame::Phase::Generate) return;
        const Action &candidate = s.actions.span(f.actions)[f.index];
        if (!candidate.possible) {
            --s.actions.data.size;
            --f.actions.count;
        } else if (candidate.pending < 0 && candidate.guaranteed >= f.upper && candidate.possible == f.maxWins) {
            // 若每个观测都只剩一张图，总分和胜局数均已触顶。仍按正常路径扣账和回放。
            bool separate = true;
            const span<const Workspace::Case> children{s.cases.data.data + candidate.children.offset, (int)candidate.children.count};
            for (int j = 1; j < candidate.children.count; ++j)
                if (children[j].observation == children[j - 1].observation) {
                    separate = false;
                    break;
                }
            if (separate) break;
        }
    }
    if (f.actions.count > 1) {
        Action *first = s.actions.data.data + f.actions.offset;
        std::make_heap(first, first + f.actions.count);
    }
}

bool BruteForce::same(const Pool::Search &s, int cell, int digit) {
    for (const Workspace::Case &e : s.cases.span(s.stack[s.stack.size - 1].cases))
        if (s.digits.data[s.layouts[e.id].digits.offset + cell] != digit) return false;
    return true;
}

void BruteForce::reduce(Pool::Search &s) {
    using Candidate = Workspace::Candidate;
    Workspace &workspace = getWorkspace();
    vector<Candidate> &moves = workspace.candidates;
    const vectorPool<int> &cells = workspace.cells;
    const Workspace::Frame &f = s.stack[s.stack.size - 1];
    auto contains = [&](vectorPool<int>::vector part, int cell) {
        for (int x : cells.span(part))
            if (cell == x) return true;
        return false;
    };
    auto dominated = [&](int i) {
        const Candidate &a = moves[i];
        for (int j = 0; j < moves.size; ++j) {
            const Candidate &b = moves[j];
            if (i == j || b.plan.move.cell < 0 || b.plan.move.kind != zini::Move::Kind::Chord || b.combined > a.combined) continue;
            int spare = int(a.combined) - int(b.combined);
            if (b.opens.count + spare < a.opens.count || b.flags.count > a.flags.count + spare) continue;
            if (i < j && a.combined == b.combined && a.opens.count == b.opens.count && a.flags.count == b.flags.count) continue;
            // 换招节省的单开必须足够补齐漏开的格和额外旗费。
            for (int x : cells.span(a.opens))
                if (!contains(b.opens, x) && --spare < 0) break;
            if (spare < 0) continue;
            for (int x : cells.span(b.flags))
                if (!contains(a.flags, x)) --spare;
            if (spare < 0) continue;
            bool safe = true;
            if (a.combined != b.combined) {
                for (const Workspace::Case &e : s.cases.span(f.cases))
                    if (survives(s, a.plan, e.id) && !survives(s, b.plan, e.id)) {
                        safe = false;
                        break;
                    }
            }
            if (safe) return true;
        }
        return false;
    };
    auto postpone = [&](const Candidate &a) {
        const zini::Move &m = a.plan.move;
        if (a.combined || m.kind != zini::Move::Kind::Chord || m.addFlags || m.removeFlags) return false;
        int id = s.cases.span(f.cases)[0].id;
        for (int x : cells.span(a.opens)) {
            int digit = s.digits.data[s.layouts[id].digits.offset + x];
            if (digit <= 0 || !same(s, x, digit)) return false;
            // 新数字若能继续双击至少两格，推迟会失去后续中心。
            int hidden = 0;
            for (int y : s.topology.adjacent(x))
                if (!s.revealed.test(y) && !contains(a.opens, y)) ++hidden;
            if (hidden > digit + 1) return false;
        }
        return true;
    };
    int active = 0;
    for (int i = 0; i < moves.size; ++i) {
        if (dominated(i)) {
            moves[i].plan.move.cell = -1;
            continue;
        }
        moves[i].postpone = postpone(moves[i]);
        if (!moves[i].postpone) ++active;
    }
    int kept = 0;
    for (int i = 0; i < moves.size; ++i)
        if (moves[i].plan.move.cell >= 0 && (!active || !moves[i].postpone)) moves[kept++] = moves[i];
    moves.size = kept;
}

// 余击只取决于雷图、已揭集合及已付费的旗位。共享策略还依赖已付总击数和剩余雷图集合。
U128 BruteForce::identity(const Pool::Search &s, int id) {
    U128Hasher hash;
    hash.mix(id);
    for (int i = 0; i < s.revealed.wordCount(); ++i)
        hash.mix(s.revealed.word(i), s.state.usedFlags.word(i));
    return hash.finalize();
}

// 两图在所有共同安全格上数字相同，首次区分必炸掉其中一图。
// 只为新加入批次的图追加互斥边，每条边只存一次，指向较早加入的图。
template <bool Cancellable>
void BruteForce::extend(Cancellation *task, Pool::Search &s) {
    for (; s.linked < s.prefix; ++s.linked) {
        if constexpr (Cancellable)
            if (!task->running()) return;
        const int i = s.linked;
        Workspace::Layout &a = s.layouts[s.order[i]];
        a.conflicts = s.conflicts.push_back();
        const signed char *x = s.digits.data.data + a.digits.offset;
        for (int j = 0; j < i; ++j) {
            const signed char *y = s.digits.data.data + s.layouts[s.order[j]].digits.offset;
            int k = 0;
            for (; k < s.rootHidden.size; ++k) {
                const int cell = s.rootHidden[k];
                if (x[cell] != y[cell] && x[cell] >= 0 && y[cell] >= 0) break;
            }
            if (k == s.rootHidden.size) s.conflicts.push_back(a.conflicts, s.order[j]);
        }
    }
}

// 同一观测内贪心配对，每张图至多扣减一次。
BruteForce::Fixed BruteForce::discount(Pool::Search &s, mss::size_t first, int count, int &wins) {
    if (count < 2 || !s.conflicts.data.size) return 0;
    Workspace &workspace = getWorkspace();
    vector<int> &partner = workspace.partner;
    if (partner.size < s.layouts.size) {
        int old = partner.size;
        partner.resize(s.layouts.size);
        std::fill(partner.data + old, partner.data + partner.size, -1);
    }
    Fixed loss = 0;
    const Workspace::Case *entries = s.cases.data.data + first;
    for (int i = 0; i < count; ++i) {
        int id = entries[i].id;
        partner[id] = i;
        for (int other : s.conflicts.span(s.layouts[id].conflicts)) {
            if (partner[other] < 0) continue;
            loss += std::min(entries[i].upper, entries[partner[other]].upper);
            partner[id] = partner[other] = -1;
            --wins;
            break;
        }
    }
    for (int i = 0; i < count; ++i)
        partner[entries[i].id] = -1;
    return loss;
}

template <bool Cancellable>
void BruteForce::begin(Cancellation *task, Pool::Search &s, mss::size_t first, int count, Fixed need) {
    using Frame = Workspace::Frame;
    bool root = s.stack.size == 0;
    Frame frame{};
    frame.need = need;
    frame.cases = {first, count};
    frame.branches = s.branches.push_back();
    frame.actions = s.actions.push_back();
    frame.children = s.cases.push_back();
    frame.best.wins = s.wins.push_back();
    frame.phase = Frame::Phase::Choose;
    const Workspace::Case &head = s.cases.data[first];
    if (head.cached) {
        const Workspace::Answer &answer = s.answers[head.answer];
        frame.best.score = answer.score;
        for (Workspace::Win win : s.traces.span(answer.wins))
            s.wins.push_back(frame.best.wins, win);
        frame.phase = Frame::Phase::Done;
        s.stack.push_back(frame);
        return;
    }
    U128Hasher hash;
    if (!root) {
        U128 key = identity(s, -1);
        hash.mix(key.lo, key.hi, s.state.clicks());
    }
    int old = 0;
    U128 older{};
    Fixed extraUpper = 0;
    for (const Workspace::Case &entry : s.cases.span(frame.cases)) {
        frame.upper += entry.upper;
        if (entry.upper <= 0) frame.tiedWins = true;
        if (!root) {
            frame.guaranteed = std::max(frame.guaranteed, entry.upper);
            hash.mix(entry.id);
            if (s.layouts[entry.id].rank < s.old) {
                ++old;
                older = hash.finalize();
            } else
                extraUpper += entry.upper;
        }
    }
    if (root && !s.specified) frame.guaranteed = s.recommendedScore;
    frame.maxWins = count;
    frame.upper -= discount(s, first, count, frame.maxWins);
    if (!root) {
        frame.key = hash.finalize();
        if (old && old < count) {
            if (const int *index = s.strategies.find(older)) {
                const Fixed score = s.answers[*index].score;
                if (score + extraUpper < frame.upper) frame.tiedWins = true;
                frame.upper = std::min(frame.upper, score + extraUpper);
                frame.guaranteed = std::max(frame.guaranteed, score);
            }
        }
        if (frame.upper < need) {
            frame.anySkipped = true;
            frame.phase = Frame::Phase::Done;
        } else if (count == 2 && frame.maxWins == 1) {
            const Workspace::Case &a = s.cases.span(frame.cases)[0], &b = s.cases.span(frame.cases)[1];
            const Workspace::Case &win = a.upper >= b.upper ? a : b;
            frame.best.score = win.upper;
            s.wins.push_back(frame.best.wins, {win.id, win.minimum});
            frame.phase = Frame::Phase::Done;
        }
    }
    s.stack.push_back(frame);
    if (frame.phase != Frame::Phase::Choose) return;
    prepareActions<Cancellable>(task, s);
}

template <bool Cancellable>
void BruteForce::prepareActions(Cancellation *task, Pool::Search &s) {
    // 共享观测展开子局面，或根层已启用方案表。后续批次只追加新雷图。
    if (s.tables.size || (s.stack.size > 1 && s.sharedQuery)) {
        s.enableTables();
        Workspace &workspace = getWorkspace();
        vector<Workspace::Quote> &quotes = workspace.quotes;
        quotes.resize(s.stack[s.stack.size - 1].cases.count);
        std::fill_n(quotes.data, quotes.size, Workspace::Quote{-1, false});
        vector<PlanTable::Cost> &costs = workspace.costs;
        costs.clear();
    }
    if (s.stack.size == 1 && s.specified) {
        Workspace::Action action{};
        action.plan = s.roots[s.root];
        s.actions.push_back(s.stack[0].actions, action);
        group<Cancellable>(task, s);
    } else
        generate<Cancellable>(task, s);
}

void BruteForce::reveal(Pool::Search &s, int id) {
    const Workspace::Frame &f = s.stack[s.stack.size - 1];
    const zini::ClickPlans::Plan &plan = s.actions.span(f.actions)[f.index].plan;
    const signed char *digits = s.digits.data.data + s.layouts[id].digits.offset;
    Workspace::Change change{s.opened.push_back(), 0, {}};
    U128Hasher hash;
    auto open = [&](int cell) {
        if (s.revealed.test(cell)) return;
        s.revealed.set(cell);
        s.state.board.cells[0][cell] = (probability::ObservedBoard::CellState)digits[cell];
        s.opened.push_back(change.opened, cell);
        hash.mix(cell, digits[cell]);
    };
    ++s.state.opens;
    if (s.actions.span(f.actions)[f.index].combined) {
        open(plan.move.cell);
        ++s.state.opens;
    }
    if (plan.move.kind == zini::Move::Kind::Open)
        open(plan.move.cell);
    else {
        int bit = 1;
        for (int cell : s.topology.adjacent(plan.move.cell)) {
            if (plan.opened & bit)
                open(cell);
            else if (!s.revealed.test(cell) && !s.state.usedFlags.test(cell)) {
                change.fresh |= bit;
                s.state.usedFlags.set(cell);
            }
            bit <<= 1;
        }
    }
    // 按固定邻格顺序展开，观测相同的分支得到相同的格号和数字序列。
    for (int i = 0; i < change.opened.count; ++i) {
        int cell = s.opened.span(change.opened)[i];
        if (!digits[cell])
            for (int next : s.topology.adjacent(cell))
                open(next);
    }
    s.hiddenSafe -= change.opened.count;
    change.observation = hash.finalize();
    s.changes.push_back(change);
}

void BruteForce::undo(Pool::Search &s) {
    const Workspace::Change change = s.changes[--s.changes.size];
    if (change.fresh) {
        const Workspace::Frame &f = s.stack[s.stack.size - 1];
        int center = s.actions.span(f.actions)[f.index].plan.move.cell;
        int bit = 1;
        for (int cell : s.topology.adjacent(center)) {
            if (change.fresh & bit) s.state.usedFlags.reset(cell);
            bit <<= 1;
        }
    }
    for (int cell : s.opened.span(change.opened)) {
        s.revealed.reset(cell);
        s.state.board.cells[0][cell] = probability::ObservedBoard::CellState::Hidden;
    }
    const Workspace::Frame &parent = s.stack[s.stack.size - 1];
    s.state.opens -= 1 + s.actions.span(parent.actions)[parent.index].combined;
    s.hiddenSafe += change.opened.count;
    s.opened.pop_back(change.opened);
}

void BruteForce::buildPlans(Pool::Search &s, int id) {
    const Workspace::Layout &layout = s.layouts[id];
    s.tables[layout.rank] = PlanTable().build(s.topology, s.digits.data.data + layout.digits.offset, s.rootHidden,
                                              s.rootFlags, layout.minimum - s.rootPaid, layout.budget - s.rootPaid, s.plans);
}

BruteForce::Fixed BruteForce::score(Pool::Search &s, int id, int clicks) {
    if (s.config.scoring.probability()) return clicks != 0;
    int bv = s.layouts[id].threeBV;
    unsigned long long key = ((unsigned long long)bv << 32) | clicks;
    if (const Fixed *value = s.rewards.find(key)) return *value;
    zini::Scoring::Board board{s.topology.rows(), s.topology.cols(), s.state.board.totalMines, bv};
    long double reward = zini::Scoring().score(s.config.scoring, board, clicks);
    long double scaled = std::round(std::ldexp(reward, s.shift));
    Fixed value;
    value.hi = (std::uint64_t)std::ldexp(scaled, -64);
    value.lo = (std::uint64_t)(scaled - std::ldexp((long double)value.hi, 64));
    s.rewards.emplace(key, value);
    return value;
}

// 按观测分组，用分量表收紧候选上界。组内保持根批次的排名，旧批次始终是前缀。
template <bool Cancellable>
void BruteForce::group(Cancellation *task, Pool::Search &s) {
    using Case = Workspace::Case;
    Workspace::Frame &f = s.stack[s.stack.size - 1];
    f.index = f.actions.count - 1;
    Workspace::Action &a = s.actions.span(f.actions)[f.index];
    a.children = s.cases.push_back();
    Workspace &workspace = getWorkspace();
    DynamicBitset &common = workspace.common;
    DynamicBitset &skip = workspace.skip;
    vector<Workspace::Quote> &quotes = workspace.quotes;
    vector<PlanTable::Cost> &costs = workspace.costs;
    const int spent = s.state.clicks();
    const bool single = a.plan.move.kind == zini::Move::Kind::Open;
    const bool estimateMove = single || CountBits()(a.plan.opened) >= 2;
    bool zero = single && !(s.specified && s.stack.size == 1);
    Fixed upper = 0;
    const int cell = a.plan.move.cell;
    // 按雷图、已揭格和已付旗跨批次复用估价。缓存满后新结果只在当前帧内共享。
    auto price = [&](int id, const PlanTable::Result &table, Workspace::Quote &quote) {
        const U128 key = identity(s, id);
        if (const int *offset = s.priceIndex.find(key)) {
            quote.saved = true;
            quote.offset = *offset;
            return;
        }
        quote.saved = s.prices.size < (1 << 20);
        vector<PlanTable::Cost> &target = quote.saved ? s.prices : costs;
        quote.offset = target.size;
        target.resize(quote.offset + s.topology.cellCount());
        const signed char *digits = s.digits.data.data + s.layouts[id].digits.offset;
        PlanTable().estimate(s.topology, digits, s.revealed, s.state.usedFlags, table, s.plans, target.data + quote.offset);
        if constexpr (Cancellable)
            if (task->cancelled()) {
                target.size = quote.offset;
                return;
            }
        if (quote.saved) s.priceIndex.emplace(key, quote.offset);
    };
    auto restart = [&]() {
        // 只撤销未完成的候选，续搜保留父帧、完整的方案表和已查余击。
        s.cases.data.size = f.children.offset;
        s.actions.data.size = f.actions.offset;
        f.actions.count = 0;
        f.phase = Workspace::Frame::Phase::Generate;
    };
    for (int i = 0; i < f.cases.count; ++i) {
        if constexpr (Cancellable)
            if (!(i & 255) && (i || !(f.index & 31)) && !task->running()) return restart();
        Case entry = s.cases.span(f.cases)[i];
        const Workspace::Layout &layout = s.layouts[entry.id];
        const signed char *digits = s.digits.data.data + layout.digits.offset;
        if (single ? digits[cell] < 0 : !survives(s, a.plan, entry.id)) {
            zero = false;
            continue;
        }
        using Coverage = PlanTable::Result::Coverage;
        bool exact = a.forced || (single && entry.minimum == spent + s.hiddenSafe);
        int lower = entry.minimum;
        if (!exact && s.tables.size && estimateMove) {
            const PlanTable::Result &table = s.tables[layout.rank];
            if (table.coverage == Coverage::Unbuilt && lower < spent + s.hiddenSafe) {
                buildPlans(s, entry.id);
                if constexpr (Cancellable)
                    if (task->cancelled()) return restart();
            }
            const bool complete = table.coverage == Coverage::Complete;
            if (complete || (table.coverage == Coverage::RootOptimum && lower == layout.minimum)) {
                Workspace::Quote &quote = quotes[i];
                if (quote.offset < 0) {
                    price(entry.id, table, quote);
                    if constexpr (Cancellable)
                        if (task->cancelled()) return restart();
                }
                const PlanTable::Cost &cost = (quote.saved ? s.prices : costs)[quote.offset + cell];
                int extra = single ? std::min(1, cost.open) : cost.chord;
                exact = complete || !extra;
                lower += exact ? extra : 1;
            }
        }
        if (exact && layout.budget >= 0 && lower > layout.budget) {
            zero = false;
            continue;
        }
        int paid = spent + 1, remaining = s.hiddenSafe - 1;
        // 非零单开只看数字。仅零区和双击需要实际展开观测。
        const bool direct = single && digits[cell] > 0;
        if (direct) {
            entry.observation = {0, (unsigned)digits[cell]};
            zero = false;
        } else {
            reveal(s, entry.id);
            const Workspace::Change &change = s.changes[s.changes.size - 1];
            entry.observation = change.observation;
            if (zero) {
                if (!i) {
                    common.resize(s.topology.cellCount());
                    common.clear();
                    for (int x : s.opened.span(change.opened))
                        if (!digits[x]) common.set(x);
                } else {
                    common &= s.revealed;
                    common.forEachSetBit([&](int x) {
                        if (digits[x]) common.reset(x);
                    });
                }
            }
            paid = s.state.clicks();
            remaining = s.hiddenSafe;
        }
        lower = std::max(lower, paid + (remaining != 0));
        entry.cached = false;
        entry.exact = exact || lower == paid + remaining;
        entry.uncharged = entry.exact && remaining && !a.forced;
        if (!entry.exact) {
            if (direct) s.revealed.set(cell);
            const Workspace::Distance *cached = s.distance.find(identity(s, entry.id));
            if (direct) s.revealed.reset(cell);
            if (cached) {
                lower = std::max(lower, paid + cached->clicks + !cached->exact);
                entry.exact = cached->exact || lower == paid + remaining;
            }
        }
        if (!direct) undo(s);
        if (!exact && layout.budget >= 0 && lower > layout.budget) continue;
        if (lower != entry.minimum) entry.upper = score(s, entry.id, lower);
        entry.minimum = lower;
        upper += entry.upper;
        s.cases.push_back(a.children, entry);
    }
    if (zero) skip |= common;
    if (!a.forced && !s.specified && upper < std::max(f.guaranteed, f.need)) {
        if (upper < f.need) f.anySkipped = true;
        s.cases.pop_back(a.children);
        return;
    }
    if (a.children.count > 1) {
        Case *first = s.cases.data.data + a.children.offset;
        std::sort(first, first + a.children.count, [&](const Case &a, const Case &b) {
            if (a.observation.lo != b.observation.lo) return a.observation.lo < b.observation.lo;
            if (a.observation.hi != b.observation.hi) return a.observation.hi < b.observation.hi;
            return s.layouts[a.id].rank < s.layouts[b.id].rank;
        });
    }
    if (s.strategies.size()) {
        for (int i = 0; i < a.children.count;) {
            int start = i++;
            Case *first = s.cases.data.data + a.children.offset;
            while (i < a.children.count && first[i].observation == first[start].observation) ++i;
            if (i - start < 2) continue;
            bool direct = single && s.digits.data[s.layouts[first[start].id].digits.offset + cell] > 0;
            if (direct) s.revealed.set(cell);
            else reveal(s, first[start].id);
            U128 key = identity(s, -1);
            U128Hasher hash;
            hash.mix(key.lo, key.hi, direct ? spent + 1 : s.state.clicks());
            if (direct) s.revealed.reset(cell);
            else undo(s);
            for (int j = start; j < i; ++j) hash.mix(first[j].id);
            if (const int *answer = s.strategies.find(hash.finalize())) {
                for (int j = start; j < i; ++j) {
                    first[j].cached = true;
                    first[j].answer = *answer;
                }
            }
        }
    }
    estimate(s);
}

// 各观测可独立选策略。每组至少能按其中一张已知精确余击的图走完。
void BruteForce::estimate(Pool::Search &s) {
    Workspace::Frame &f = s.stack[s.stack.size - 1];
    Workspace::Action &a = s.actions.span(f.actions)[f.index];
    a.upper = a.guaranteed = 0;
    a.pending = -1;
    a.singleEstimate = a.largestBranch = 0;
    a.possible = a.children.count;
    Fixed largest = 0;
    int i = 0;
    while (i < a.children.count) {
        int first = i;
        Fixed single = 0, upper = 0;
        Fixed guaranteed = 0;
        const Workspace::Case &head = s.cases.span(a.children)[i];
        if (head.cached) {
            single = upper = guaranteed = s.answers[head.answer].score;
            while (i < a.children.count && s.cases.span(a.children)[i].observation == head.observation) ++i;
        } else {
            do {
                const Workspace::Case &entry = s.cases.span(a.children)[i];
                single = std::max(single, entry.upper);
                upper += entry.upper;
                if (entry.exact)
                    guaranteed = std::max(guaranteed, entry.upper);
                else if (a.pending < 0 || entry.upper > largest) {
                    largest = entry.upper;
                    a.pending = i;
                }
                ++i;
            } while (i < a.children.count && s.cases.span(a.children)[i].observation == head.observation);
            upper -= discount(s, a.children.offset + first, i - first, a.possible);
        }
        a.upper += upper;
        a.singleEstimate += single;
        a.largestBranch = std::max(a.largestBranch, upper);
        a.guaranteed += guaranteed;
    }
    f.guaranteed = std::max(f.guaranteed, a.guaranteed);
}

// 只收紧堆顶的一张图。预算失败只排除当前及更小的余击预算。
template <bool Cancellable>
bool BruteForce::tighten(Cancellation *task, Pool::Search &s, Grid<char> &mines, unsigned long long &remaining) {
    Workspace::Frame &f = s.stack[s.stack.size - 1];
    Workspace::Action &a = s.actions.span(f.actions)[0];
    Workspace::Case &entry = s.cases.span(a.children)[a.pending];
    const Workspace::Layout &layout = s.layouts[entry.id];
    reveal(s, entry.id);
    int paid = s.state.clicks(), budget = layout.budget;
    U128 key = identity(s, entry.id);
    Workspace::Distance *cached = s.distance.find(key);
    int minimum = -1;
    if (cached && cached->exact)
        minimum = paid + cached->clicks;
    else if (!cached || budget < 0 || budget - paid > cached->clicks) {
        if (!cached && !s.charge(remaining)) {
            undo(s);
            return false;
        }
        // 未启表时每次未命中都要跑一次 DOM。根层累计超过逐格单开一轮的工作量，
        // 从当前查询起按需建表，不再等待进入子层。跨批次和续搜共用累计值。
        if (!s.tables.size && s.stack.size == 1 && s.published.queries > (unsigned long long)s.rootHidden.size)
            s.enableTables();
        if (!s.sharedQuery) {
            const Workspace::Case *children = s.cases.data.data + a.children.offset;
            s.sharedQuery = (a.pending && children[a.pending - 1].observation == entry.observation) ||
                            (a.pending + 1 < a.children.count && children[a.pending + 1].observation == entry.observation);
        }
        // 共享观测在当前批次就会产生子局面，根查询和子局面复用同一张表。
        if (!s.tables.size && s.sharedQuery) s.enableTables();
        const signed char *digits = s.digits.data.data + layout.digits.offset;
        using Coverage = PlanTable::Result::Coverage;
        if (s.tables.size && s.tables[layout.rank].coverage == Coverage::Unbuilt)
            buildPlans(s, entry.id);
        if (s.tables.size && s.tables[layout.rank].coverage == Coverage::Complete) {
            int left = PlanTable().minimum(s.topology, digits, s.revealed, s.state.usedFlags, s.tables[layout.rank], s.plans);
            if (left >= 0 && (budget < 0 || paid + left <= budget)) minimum = paid + left;
        } else if (s.stack.size == 1 && !layout.rank && a.plan.move == s.firstMove) {
            // 单图时已证出这招可以达到根最优值。后续批次沿用该证据，查询仍照常扣账。
            minimum = layout.minimum;
        } else {
            for (int i = 0; i < s.rootHidden.size; ++i) {
                const int cell = s.rootHidden[i];
                mines[0][cell] = digits[cell] < 0;
            }
            minimum = zini::Dom().minimum(mines, s.state, budget);
        }
        if constexpr (Cancellable) {
            if (task->cancelled()) {
                undo(s);
                if (!cached) --s.published.queries;
                return false;
            }
        }
        Workspace::Distance value{(minimum < 0 ? budget : minimum) - paid, minimum >= 0};
        if (cached)
            *cached = value;
        else
            s.distance.emplace(key, value);
    }
    undo(s);
    if (minimum < 0) {
        for (int i = a.pending + 1; i < a.children.count; ++i)
            s.cases.span(a.children)[i - 1] = s.cases.span(a.children)[i];
        --a.children.count;
    } else {
        if (minimum != entry.minimum) entry.upper = score(s, entry.id, minimum);
        entry.minimum = minimum;
        entry.exact = true;
    }
    Workspace::Action *first = s.actions.data.data + f.actions.offset;
    std::pop_heap(first, first + f.actions.count);
    f.index = f.actions.count - 1;
    estimate(s);
    std::push_heap(first, first + f.actions.count);
    return true;
}

template <bool Cancellable>
void BruteForce::branch(Cancellation *task, Pool::Search &s) {
    using Frame = Workspace::Frame;
    Frame &f = s.stack[s.stack.size - 1];
    const Fixed target = std::max({f.need, f.guaranteed, f.best.score});
    if (f.possible < target) {
        if (f.possible < f.need) f.anySkipped = true;
        s.wins.pop_back(f.trial.wins);
        f.phase = Frame::Phase::Choose;
        return;
    }
    while (f.cursor < f.branches.count) {
        const Workspace::Branch &b = s.branches.span(f.branches)[f.cursor++];
        const Workspace::Case &entry = s.cases.data[b.first];
        if (b.count == 1) {
            f.trial.score += entry.upper;
            s.wins.push_back(f.trial.wins, {entry.id, entry.minimum});
        } else {
            reveal(s, entry.id);
            f.possible -= b.upper;
            begin<Cancellable>(task, s, b.first, b.count, target > f.possible ? target - f.possible : Fixed{});
            return;
        }
    }
    if (f.selected.cell < 0 || f.trial.score > f.best.score ||
        (f.trial.score == f.best.score && f.trial.wins.count > f.best.wins.count)) {
        f.selected = s.actions.span(f.actions)[f.index].plan.move;
        f.best.score = f.trial.score;
        f.best.wins.count = f.trial.wins.count;
        for (int i = 0; i < f.best.wins.count; ++i)
            s.wins.span(f.best.wins)[i] = s.wins.span(f.trial.wins)[i];
    }
    s.wins.data.size = f.best.wins.offset + f.best.wins.count;
    f.phase = Frame::Phase::Choose;
}

long double BruteForce::Result::Move::logDifference(const Move &other) const {
    assert_(completed == other.completed, "分差须基于同一批雷图");
    Fixed a(lo), b(other.lo);
    a.hi = hi;
    b.hi = other.hi;
    if (a == b) return 0;
    const Fixed lower = std::min(a, b);
    const Fixed delta = std::max(a, b) - lower;
    // 相同的定点尺度和总雷图数在比值中抵消，先做整数减法保留低位差异。
    const long double gap = lower == 0 ? std::numeric_limits<long double>::infinity()
                                       : std::log1p(delta.value(0) / lower.value(0)) / std::log(2.L);
    return a < b ? -gap : gap;
}

void BruteForce::summarize(Pool::Search &s) {
    const Workspace::Frame &f = s.stack[0];
    Result &result = s.batch;
    Workspace &workspace = getWorkspace();
    vector<int> &wonAt = workspace.wonAt;
    wonAt.resize(s.prefix);
    std::fill_n(wonAt.data, s.prefix, -1);
    for (Workspace::Win win : s.wins.span(f.best.wins))
        wonAt[s.layouts[win.id].rank] = win.clicks;
    vectorPool<Result::Distribution>::vector distribution = result.distributions.push_back();
    for (int i = 0; i < s.order.size; ++i) {
        const Workspace::Layout &layout = s.layouts[s.order[i]];
        if (!distribution.count || result.distributions.data[result.distributions.data.size - 1].ratio != layout.ratio)
            result.distributions.push_back(distribution, {layout.ratio, result.winsByExtraClicks.push_back(), 0, 0});
        Result::Distribution &row = result.distributions.data[result.distributions.data.size - 1];
        if (i >= s.prefix)
            ++row.unsearched;
        else if (wonAt[i] < 0)
            ++row.discarded;
        else {
            int extra = wonAt[i] - layout.minimum;
            assert_(extra >= 0, "策略总击数低于单图最少总击数");
            while (row.won.count <= extra)
                result.winsByExtraClicks.push_back(row.won, 0);
            ++result.winsByExtraClicks.data[row.won.offset + extra];
        }
    }
    Fixed total = f.best.score;
    Result::Move move;
    move.move = f.selected;
    move.score = total.value(s.shift) / s.published.totalLayouts;
    move.completed = s.prefix;
    move.won = (int)f.best.wins.count;
    move.reachedUpperBound = s.prefix == s.order.size && f.best.score == f.upper;
    move.distribution = distribution;
    move.lo = total.lo;
    move.hi = total.hi;
    int best = result.recommended;
    if (best < 0 || total > s.recommendedScore ||
        (total == s.recommendedScore && move.won > result.moves[best].won)) {
        s.recommendedScore = total;
        result.recommended = result.moves.size;
    }
    result.moves.push_back(move);
}

void BruteForce::complete(Pool::Search &s) {
    const Workspace::Frame &f = s.stack[s.stack.size - 1];
    s.branches.pop_back(f.branches);
    s.actions.pop_back(f.actions);
    s.cases.pop_back(f.children);
    if (s.stack.size > 1) {
        // 达不到父层要求时，尚未搜索的动作仍可能改善本层结果。
        const bool exact = !f.anySkipped || f.best.score >= f.need;
        if (exact && !s.cases.data[f.cases.offset].cached && s.strategies.size() < (1 << 19) && !s.strategies.find(f.key)) {
            Workspace::Answer answer{f.best.score, s.traces.push_back()};
            for (Workspace::Win win : s.wins.span(f.best.wins))
                s.traces.push_back(answer.wins, win);
            s.strategies.emplace(f.key, s.answers.size);
            s.answers.push_back(answer);
        }
        const Workspace::Answer best = f.best;
        --s.stack.size;
        undo(s);
        // 子层最佳胜局紧接父层当前试算的尾部，无需复制。
        Workspace::Frame &parent = s.stack[s.stack.size - 1];
        if (!exact) {
            if (parent.need > std::max(parent.best.score, parent.guaranteed)) parent.anySkipped = true;
            s.wins.pop_back(parent.trial.wins);
            parent.phase = Workspace::Frame::Phase::Choose;
            return;
        }
        parent.possible += best.score;
        parent.trial.score += best.score;
        parent.trial.wins.count += best.wins.count;
        return;
    }
    if (f.selected.cell >= 0) summarize(s);
    if (!s.specified) s.previousMove = f.selected;
    s.stack.clear();
    s.cases.data.clear();
    s.wins.data.clear();
    if (s.specified && ++s.root < s.roots.size) return;
    s.root = 0;
    s.running = s.prefix < s.order.size && s.batch.moves.size;
    Result &out = s.published;
    out.completion = s.running ? Result::Completion::Partial : Result::Completion::Finished;
    out.recommended = s.batch.recommended;
    out.moves.swap(s.batch.moves);
    out.distributions.data.swap(s.batch.distributions.data);
    out.winsByExtraClicks.data.swap(s.batch.winsByExtraClicks.data);
    s.batch.moves.clear();
    s.batch.distributions.data.clear();
    s.batch.winsByExtraClicks.data.clear();
    s.batch.recommended = -1;
    // 仅完整前缀可发布。批次边界不依赖调用方怎样切分查询额度。
    s.old = s.prefix;
    s.prefix += std::min(s.prefix, (int)s.order.size - s.prefix);
}

void BruteForce::advance(unsigned long long queryBudget, Pool &pool, Result &result) {
    advanceTo(queryBudget, std::numeric_limits<int>::max(), pool, result);
}

void BruteForce::advanceTo(unsigned long long queryBudget, int completed, Pool &pool, Result &result) {
    if (!pool.search) {
        result = Result{};
        result.scoring = pool.scoring;
        result.minThrP = pool.minThrP;
        result.totalLayouts = pool.totalLayouts;
        result.rootDomCalls = pool.rootDomCalls;
        return;
    }
    Pool::Search &s = *pool.search;
    using Frame = Workspace::Frame;
    Workspace &workspace = getWorkspace();
    Grid<char> &mines = workspace.mines;
    if (!queryBudget) {
        result = s.published;
        return;
    }
    // 根局面已揭格在本次续搜的所有雷图中均为空，只初始化一次。
    mines.resize(s.topology.rows(), s.topology.cols(), 0);
    Cancellation::Check().dispatch([&]<bool Cancellable>(Cancellation *task) {
        unsigned steps = 0;
        while (s.running) {
            if constexpr (Cancellable)
                if (!(steps++ & 15) && !task->running()) break;
            if (!s.stack.size) {
                if (s.old >= completed) break;
                if (!s.hiddenSafe || (s.specified && !s.roots.size)) {
                    s.running = false;
                    s.published.completion = Result::Completion::Finished;
                    break;
                }
                if (!s.root) extend<Cancellable>(task, s);
                if (s.linked != s.prefix) break;
                for (int i = 0; i < s.prefix; ++i) {
                    int id = s.order[i], minimum = s.layouts[id].minimum;
                    s.cases.data.push_back({id, minimum, score(s, id, minimum), {}, true, false, false, {}});
                }
                begin<Cancellable>(task, s, 0, s.prefix, 0);
            }
            Frame &f = s.stack[s.stack.size - 1];
            if (f.phase == Frame::Phase::Generate) {
                if constexpr (Cancellable)
                    if (!task->running()) break;
                f.phase = Frame::Phase::Choose;
                prepareActions<Cancellable>(task, s);
                continue;
            }
            if (f.phase == Frame::Phase::Choose) {
                if (!f.actions.count ||
                    (f.selected.cell >= 0 && f.best.score >= f.upper && (!f.tiedWins || f.best.wins.count == f.maxWins))) {
                    f.phase = Frame::Phase::Done;
                    continue;
                }
                f.index = 0;
                Workspace::Action *first = s.actions.data.data + f.actions.offset;
                Workspace::Action &top = *first;
                if (top.upper < std::max({f.best.score, f.need, f.guaranteed})) {
                    if (top.upper < f.need) f.anySkipped = true;
                    f.phase = Frame::Phase::Done;
                    continue;
                }
                bool skip = f.selected.cell >= 0 && top.upper <= f.best.score && top.possible <= f.best.wins.count;
                if (!skip && top.pending >= 0) {
                    if (!tighten<Cancellable>(task, s, mines, queryBudget)) break;
                    continue;
                }
                // 只给实际展开的观测扣账。表内已证余击与 DOM 共用同一距离键，
                // 缓存命中、强制招和终局免查。额度耗尽时保留堆顶与下一张待查雷图。
                if (!skip && !top.forced) {
                    for (; top.checked < top.children.count; ++top.checked) {
                        const Workspace::Case &entry = s.cases.span(top.children)[top.checked];
                        if (!entry.uncharged || entry.cached) continue;
                        if constexpr (Cancellable)
                            if (!(top.checked & 255) && !task->running()) return;
                        const int cell = top.plan.move.cell;
                        const bool direct = top.plan.move.kind == zini::Move::Kind::Open &&
                                            s.digits.data[s.layouts[entry.id].digits.offset + cell] > 0;
                        if (direct) s.revealed.set(cell);
                        else reveal(s, entry.id);
                        U128 key = identity(s, entry.id);
                        int left = entry.minimum - s.state.clicks() - direct;
                        if (direct) s.revealed.reset(cell);
                        else undo(s);
                        if (Workspace::Distance *known = s.distance.find(key)) {
                            if (!known->exact) *known = {left, true};
                        } else {
                            if (!s.charge(queryBudget)) return;
                            s.distance.emplace(key, Workspace::Distance{left, true});
                        }
                    }
                }
                std::pop_heap(first, first + f.actions.count);
                f.index = --f.actions.count;
                if (skip) continue;
                f.trial = {0, s.wins.push_back()};
                f.cursor = 0;
                const Workspace::Action &action = first[f.index];
                f.possible = action.upper;
                s.branches.pop_back(f.branches);
                f.branches = s.branches.push_back();
                int i = 0;
                while (i < action.children.count) {
                    int start = i;
                    const Workspace::Case &head = s.cases.span(action.children)[i];
                    Fixed upper = 0;
                    if (head.cached) {
                        upper = s.answers[head.answer].score;
                        while (i < action.children.count && s.cases.span(action.children)[i].observation == head.observation) ++i;
                    } else {
                        do {
                            upper += s.cases.span(action.children)[i++].upper;
                        } while (i < action.children.count && s.cases.span(action.children)[i].observation == head.observation);
                        int wins = i - start;
                        upper -= discount(s, action.children.offset + start, i - start, wins);
                    }
                    s.branches.push_back(f.branches, {action.children.offset + start, i - start, upper});
                }
                if (f.branches.count > 1) {
                    Workspace::Branch *b = s.branches.data.data + f.branches.offset;
                    std::sort(b, b + f.branches.count,
                              [](const Workspace::Branch &x, const Workspace::Branch &y) { return x.upper > y.upper; });
                }
                f.phase = Frame::Phase::Branch;
            } else if (f.phase == Frame::Phase::Branch)
                branch<Cancellable>(task, s);
            else
                complete(s);
        }
    });
    result = s.published;
}

bool BruteForce::solve(Position::State &position, Position::Pool &positions, const vector<int> &requested, const Config &config,
                       Result &result) {
    Pool pool;
    if (!start(position, positions, requested, config, pool, result)) return false;
    if (!pool.searching()) return true;
    advance(config.queryLimit ? config.queryLimit : ~0ULL, pool, result);
    return result.recommended >= 0;
}

} // namespace mss::thrp
