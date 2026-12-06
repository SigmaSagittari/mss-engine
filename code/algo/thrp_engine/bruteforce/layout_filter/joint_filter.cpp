#include "algo/thrp_engine/bruteforce/layout_filter/joint_filter.h"

#include <algorithm>
#include <bit>
#include <compare>
#include <cstring>
#include <limits>
#include <numeric>

#include "core/compiler.h"
#include "core/datastructure/flat_hashtable.h"

namespace mss::thrp {

struct LayoutFilter::JointFilter::SearchBudget {
    using Bytes = decltype(vector<int>{}.allocatedBytes()); // 类型须和核心容器的内存扣减接口一致。
    Bytes memoryLeft;
    unsigned long long visited;
    const std::function<void(const unsigned long long &)> &progress;

    template <typename T> void release(vector<T> &items) { memoryLeft += items.release(); }

    template <typename Key, typename Value, typename Hash>
    void release(FlatHashTable<Key, Value, Hash> &table) {
        memoryLeft += table.allocatedBytes();
        table = {};
    }

    template <typename... Tables> requires (sizeof...(Tables) > 1)
    void release(Tables &...tables) {
        (release(tables), ...);
    }
};

struct LayoutFilter::JointFilter::DecisionDiagram {
    static constexpr int operationCacheLimit = 1U << 19;

    struct Weights { int bv, click; };

    struct Node;
    struct Edge {
        unsigned int node; // 决策图节点下标。0 无可行雷图，1 后缀取常数。
        int value; // 一份雷位分配的结果等于沿路径累加的边权。
        bool operator==(const Edge &) const = default;
        Edge branch(const vector<Node> &nodes, int variable, bool mine) const;
    };

    struct Node {
        Edge branches[2];
        int variable;
        int minimum;
        int maximum;
    };

    struct Key {
        Edge low, high;
        int variable;
        bool operator==(const Key &) const = default;
    };

    struct KeyHash {
        unsigned long long operator()(const Key &key) const;
    };

    struct Tables {
        FlatHashTable<Key, unsigned int, KeyHash> index;
        // minima 按雷图取两个点击数函数的最小值，limits 按剩余预算筛选雷图。
        FlatHashTable<Key, Edge, KeyHash> minima, limits;

        void release(SearchBudget &budget);
    };

    vector<Node> &nodes;
    Tables &tables;
    SearchBudget::Bytes &memoryLeft;
    bool full;

    bool clear();
    Edge choice(int variable, Edge safe, Edge mine);
    Edge minimum(Edge a, Edge b) { return apply<false>(a, b, nodes, 0, {0, 0}); }
    Edge within(Edge clicks, const vector<Node> &threeBV, Edge bv, int balance, Weights weights) {
        return apply<true>(clicks, bv, threeBV, balance, weights);
    }

  private:
    template <bool filter> Edge apply(Edge a, Edge b, const vector<Node> &right, int balance, Weights weights);
};

inline LayoutFilter::JointFilter::DecisionDiagram::Edge LayoutFilter::JointFilter::DecisionDiagram::Edge::branch(const vector<Node> &nodes, int variable, bool mine) const {
    const Node &current = nodes[node];
    if (current.variable != variable) return *this;
    Edge next = current.branches[mine];
    if (next.node) next.value += value;
    return next;
}

struct LayoutFilter::JointFilter::MineGraph {
    static constexpr int cells = Board::maxCells;
    static constexpr int windowRadius = 10;
    static constexpr int windowBits = 2 * windowRadius + 1;
    static constexpr unsigned int currentCellBit = 1U << windowRadius;
    static constexpr int nodeIdBits = 19;
    static constexpr unsigned int maxNode = (1U << nodeIdBits) - 1;

    struct Node {
        unsigned int next[2]; // 0 表示无合法后缀，1 表示已决定全部雷位。
        unsigned long long count;
    };

    struct Step {
        unsigned int neighbors;
        unsigned int fixedMines;
        unsigned int live;
        // 最多 windowRadius / 2 组，每组至少含两个已经扫过的位置。
        unsigned int groups[windowRadius / 2];
        unsigned short cell;
        unsigned short variableEnd; // 扫描这个格之前需要决定 [0, variableEnd) 的待分配格。
        unsigned char digit; // 0～8 为已揭数字，9 为尚未揭开。
        unsigned char hiddenNeighbors; // 全盘八邻域中的未揭格数，含位置已知的雷。
        unsigned char groupCount;
        bool flagged;
    };

    struct Variable {
        unsigned short cell;
        unsigned char windowBit;
    };

    struct Result {
        vector<Node> nodes;
        unsigned int root;
        int stepCount;
        int variableCount;
        Step steps[cells];
        Variable variables[cells];
    };

    // 同组雷位已经扫过，对后续每个格的数字有相同的贡献。
    unsigned int project(const Result &graph, int position, unsigned int previous) const {
        const Step &step = graph.steps[position];
        unsigned int pattern = (previous >> 1) & step.live;
        for (int i = 0; i < step.groupCount; ++i) {
            const unsigned int group = step.groups[i];
            const unsigned int old = pattern & group;
            if (!old || old == group) continue;
            unsigned int canonical = group;
            int remove = CountBits()(group ^ old);
            while (remove--) canonical ^= std::bit_floor(canonical);
            pattern ^= old ^ canonical;
        }
        return pattern;
    }

    struct Buffers;

    // 资源不足时返回 false。成功时 result 持有全部决策及其合法雷图数。
    template <int Words>
    bool buildGraph(const Board::Geometry<Words> &geometry, const BoardState<Words> &boardState,
                    const Constraints<Words> &constraints, const Cells<Words> &unknownCells, Cells<Words> &fixedMines,
                    Buffers &placement, Result &result, SearchBudget &budget);

    struct Measurement {
        vector<DecisionDiagram::Node> nodes;
        DecisionDiagram::Edge root; // 引用 nodes 的节点编号，重建决策图后失效。
    };

    template <int Words>
    bool measure(const Board::Geometry<Words> &geometry, const BoardState<Words> &boardState,
                 const Constraints<Words> &constraints, const Result &mines, Measurement &result, SearchBudget &budget);

  private:
    struct Placement;
    struct Walk;
};

struct LayoutFilter::JointFilter::FrontierStep {
    enum class Cell : unsigned char { Passive, Number, Mine, Active, RevealedCenter };

    static constexpr int cellKinds = (int)Cell::RevealedCenter + 1;
    static constexpr int contactBits = MineGraph::windowRadius;
    static constexpr int contactMask = (1 << contactBits) - 1;
    static constexpr int numberTerm = 1 << contactBits;
    static constexpr int mineTerm = numberTerm << 1;
    static constexpr int maxTerms = 12; // 化简后超过容量时回退逐盘筛选。
    static constexpr int stateIdBits = 24;
    static constexpr unsigned int stateIdMask = (1U << stateIdBits) - 1;

    struct State {
        // 位 0 对应下一个参与几何计算的格。置位表示已启动的分量可到达该格。
        unsigned short reachable;
        // 低 contactBits 位记录后续接触格，高位区分连通块、待揭数字和待插旗的雷。
        unsigned short terms[maxTerms];
        unsigned char count;

        State() : reachable(0), terms{}, count(0) {}
        bool operator==(const State &other) const;
        unsigned long long hash() const;
    };

    struct StateHash {
        unsigned long long operator()(const State &state) const { return state.hash(); }
    };

    struct Pool {
        vector<State> states;
        FlatHashTable<State, unsigned int, StateHash> index;

        bool clear(SearchBudget::Bytes &memoryLeft);
    };

    struct Transition {
        unsigned int state;
        int cost;
    };

    struct Layer {
        // contacts 是后续邻格，activations 是其中可能展开的格。
        unsigned int contacts, activations, revealedCenters;
        vector<unsigned int> transitions;
    };

    // mines.steps 按几何顺序排列。保留的格在 relevant 中，只有 active 中的格能激活接触集合。
    bool project(const MineGraph::Result &mines, const Cells<8> &relevant, const Cells<8> &active,
                 bool useRevealedCenters, Layer (&layers)[MineGraph::cells]);
    bool next(unsigned int state, Cell cell, Layer &layer, Pool &pool, SearchBudget::Bytes &memoryLeft, Transition &result) {
        // 几何状态编号限于 24 位，每个状态只有 cellKinds 条转移。
        const int at = state * cellKinds + (int)cell;
        if (at < (int)layer.transitions.size) {
            const unsigned int cached = layer.transitions[at];
            if (cached) {
                result = {(cached & stateIdMask) - 1, (int)(cached >> stateIdBits)};
                return true;
            }
        }
        return compute(state, cell, layer, pool, memoryLeft, result);
    }

  private:
    bool compute(unsigned int state, Cell cell, Layer &layer, Pool &pool, SearchBudget::Bytes &memoryLeft, Transition &result);
    bool advance(const State &state, unsigned int future, Cell cell, unsigned int revealedCenters, State &out, int &charge);
};

struct LayoutFilter::JointFilter::MineGraph::Buffers {
    using Memo = FlatHashTable<unsigned long long, unsigned int>;
    struct ScanCell {
        unsigned short cell, first, last;
    };
    // 每个约束余额占 4 位。剩余雷数超过 255 时最多编码 13 个余额。
    static constexpr int demandBits = 4, maxActive = 14;
    struct Level {
        unsigned short active[maxActive], used[8];
        int activeCount, usedCount;
    };

    Memo memo[MineGraph::cells];
    ScanCell scans[8][MineGraph::cells];
    Level levels[MineGraph::cells];
};

struct LayoutFilter::JointFilter::Workspace {
    MineGraph::Buffers placement;

    struct Measurement {
        using Memo = FlatHashTable<unsigned long long, DecisionDiagram::Edge>;

        Memo memo[2 * MineGraph::cells];
        FrontierStep::Layer layers[MineGraph::cells];
        FrontierStep::Pool frontiers;
        DecisionDiagram::Tables tables;

        void release(int stepCount, int variableCount, SearchBudget &budget);
    } measurement;

    struct Evaluation {
        struct Step {
            unsigned short scanIndex, projectThrough;
            unsigned short variable; // 仅 assignsMine 为真时使用。
            bool assignsMine, resolvesCell;
        };

        struct Layout {
            // 只记录当前窗口内的雷位，以及后续合法雷位和 3BV 的决策图节点。
            unsigned int pattern;
            unsigned int legal, bv;
            bool operator==(const Layout &) const = default;
        };
        struct LayoutHash {
            unsigned long long operator()(const Layout &layout) const {
                // 哈希输入在局部雷位和合法后缀编号之间留一位。
                constexpr int legalShift = MineGraph::windowBits + 1;
                return splitmix64(((unsigned long long)layout.legal << legalShift | layout.pattern) ^ (layout.bv * 0x9e3779b97f4a7c15ULL));
            }
        };
        template <typename Word> struct Visit {
            // 低位是几何状态编号，高位是加上偏移的有符号预算差。
            // 按本盘可能产生的预算差范围选用 8 位或 16 位。
            static constexpr int balanceBits = sizeof(Word) == sizeof(unsigned int) ? 8 : 16;
            static constexpr int balanceBias = 1 << (balanceBits - 1);
            Word word;

            Visit(unsigned int geometry, int balance) : word(geometry | ((Word)(balance + balanceBias) << FrontierStep::stateIdBits)) {}
            unsigned int geometry() const { return word & FrontierStep::stateIdMask; }
            int balance() const { return (int)(word >> FrontierStep::stateIdBits) - balanceBias; }
        };
        struct Move {
            mss::size_t destination; // 下一层分组索引加 1，0 表示没有可行后缀。
            // 每单位 3BV 权重至多 100，整盘 3BV 至多 512。
            unsigned short budgetGain, maxFutureBudget;
            FrontierStep::Cell withoutChord, withChord; // withChord 为 Passive 时没有双击分支。
            unsigned char unflagCost;
        };
        struct Group {
            mss::size_t begin, end; // 本组在 ForwardLevel::visits 中的范围。
            unsigned int bv;
            Move moves[2];
        };
        template <typename Word> struct ForwardLevel {
            vector<Group> groups;
            vector<Visit<Word>> visits;
        };
        struct Source {
            mss::size_t previous[2]; // 指向同一后继分组的上一条分支，编码为 2 * 前驱分组编号 + 雷位分支 + 1。
            bool countedForProgress;
        };
        template <typename Word> struct Answer {
            Visit<Word> visit;
            DecisionDiagram::Edge clicks;
        };
        struct Range {
            mss::size_t begin, end;
            unsigned int bv;
        };
        template <typename Word> struct AnswerLevel {
            vector<Range> ranges; // 与同一层的正推分组编号一一对应，范围指向本层的 answers。
            vector<Answer<Word>> answers;
        };
        template <typename Word> struct History {
            // 每步至多对应一个雷位或格子结算，最后再留一个终止层。
            ForwardLevel<Word> forward[2 * MineGraph::cells + 1];
            int forwardCount;
            vector<Visit<Word>> pending;
            AnswerLevel<Word> backward[2];

            History() : forwardCount(0) {}

            void release() {
                for (int i = 0; i < forwardCount; ++i) {
                    forward[i].groups.release();
                    forward[i].visits.release();
                }
                forwardCount = 0;
                pending.release();
                for (AnswerLevel<Word> &level : backward) {
                    level.ranges.release();
                    level.answers.release();
                }
            }
        };

        History<unsigned int> compact;
        History<unsigned long long> wide;
        vector<Step> steps;
        vector<Layout> layouts[2];
        FlatHashTable<Layout, mss::size_t, LayoutHash> layoutIndex;
        vector<mss::size_t> sources, index[2];
        vector<Source> origins;
        vector<DecisionDiagram::Node> clickNodes;
        DecisionDiagram::Tables tables;
        FrontierStep::Layer layers[MineGraph::cells];
        FrontierStep::Pool frontiers;

        template <typename Word> History<Word> &history() {
            if constexpr (sizeof(Word) == sizeof(unsigned int)) return compact;
            else return wide;
        }

        void releaseForwardScratch(SearchBudget &budget);
        void release(int stepCount, SearchBudget &budget);
    } evaluation;

    MineGraph::Result graph;
    MineGraph::Measurement threeBV;
};

struct LayoutFilter::JointFilter::Clicks {
    const MineGraph::Result &mines;
    const MineGraph::Measurement &threeBV;
    DecisionDiagram::Weights weights;
    SearchBudget &budget;

    using Evaluation = Workspace::Evaluation;
    using Step = Evaluation::Step;
    using Layout = Evaluation::Layout;
    using LayoutHash = Evaluation::LayoutHash;
    using Move = Evaluation::Move;
    using Group = Evaluation::Group;
    using Source = Evaluation::Source;
    using Range = Evaluation::Range;
    template <typename Word> using Visit = Evaluation::Visit<Word>;
    template <typename Word> using ForwardLevel = Evaluation::ForwardLevel<Word>;
    template <typename Word> using Answer = Evaluation::Answer<Word>;
    template <typename Word> using AnswerLevel = Evaluation::AnswerLevel<Word>;
    template <typename Word> using History = Evaluation::History<Word>;

    template <typename Word> bool solve(int spent, DecisionDiagram::Edge &clicks);

    template <int Words>
    void collect(int variable, unsigned int legal, DecisionDiagram::Edge bv, DecisionDiagram::Edge clicks,
                 Cells<Words> layout, const vector<DecisionDiagram::Node> &clickNodes, vector<LayoutFilter::Layout<Words>> &matches);

  private:
    bool prepareScan(vector<Step> &steps, FrontierStep::Layer (&layers)[MineGraph::cells]);
    bool prepareMoves(const Step &step, const vector<Layout> &before, vector<Group> &groups, vector<Layout> &after,
                      vector<mss::size_t> &sources, vector<Source> &origins, FlatHashTable<Layout, mss::size_t, LayoutHash> &index);
    template <bool resolvesCell>
    bool choices(const Move &move, unsigned int state, int balance, FrontierStep::Layer &layer,
                 FrontierStep::Pool &pool, FrontierStep::Transition (&result)[2], int &count);
    template <bool resolvesCell, typename Word>
    bool advance(const ForwardLevel<Word> &from, ForwardLevel<Word> &to, const vector<Layout> &layouts,
                 const vector<mss::size_t> &sources, vector<Source> &origins, FrontierStep::Layer &layer,
                 FrontierStep::Pool &frontiers, vector<mss::size_t> &index, vector<Visit<Word>> &pending);
    template <bool resolvesCell, typename Word>
    bool restore(const Step &step, const ForwardLevel<Word> &from, const AnswerLevel<Word> &tails, AnswerLevel<Word> &heads,
                 FrontierStep::Layer &layer, FrontierStep::Pool &frontiers, vector<mss::size_t> (&index)[2],
                 DecisionDiagram &output);
};

MSS_NOINLINE LayoutFilter::JointFilter::Workspace &LayoutFilter::JointFilter::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

struct LayoutFilter::JointFilter::MineGraph::Placement {
    vector<Node> &nodes;
    Buffers::Memo (&memo)[cells];
    const Buffers::Level (&levels)[cells];
    int (&demand)[cells], (&remaining)[cells];
    unsigned char (&feasible)[cells];
    int n;
    SearchBudget &budget;
    unsigned long long saved;
    bool full;

    ~Placement() {
        for (int i = 0; i < n; ++i) budget.release(memo[i]);
    }

    unsigned int add(int depth, int minesLeft) {
        if (full) return 0;
        if (depth == n) return 1;
        const Buffers::Level &level = levels[depth];
        // 缓存按决策深度分表，因此键只记录剩余总雷数和仍有待定格的约束余额。
        unsigned long long key = minesLeft;
        for (int i = 0; i < level.activeCount; ++i) key = (key << Buffers::demandBits) | demand[level.active[i]];
        if (const unsigned int *found = memo[depth].find(key)) return *found;

        const int left = n - depth - 1;
        bool canBeSafe = minesLeft <= left, canBeMine = minesLeft > 0;
        const int usedCount = level.usedCount;
        for (int i = 0; i < usedCount; ++i) {
            const int e = level.used[i];
            canBeSafe &= --remaining[e] >= demand[e];
            canBeMine &= demand[e] > 0;
        }
        const unsigned int safe = canBeSafe ? add(depth + 1, minesLeft) : 0;
        unsigned int mine = 0;
        if (canBeMine) {
            for (int i = 0; i < usedCount; ++i) --demand[level.used[i]];
            mine = add(depth + 1, minesLeft - 1);
        }
        for (int i = 0; i < usedCount; ++i) {
            const int e = level.used[i];
            ++remaining[e];
            demand[e] += canBeMine;
        }
        if (full) return 0;
        unsigned int id = 0;
        if (safe || mine) {
            id = nodes.size;
            if (nodes[safe].count > std::numeric_limits<unsigned long long>::max() - nodes[mine].count) {
                full = true;
                return 0;
            }
            if (id > maxNode || !nodes.push_back({{safe, mine}, nodes[safe].count + nodes[mine].count}, budget.memoryLeft)) {
                full = true;
                return 0;
            }
            feasible[depth] |= (safe ? 1 : 0) | (mine ? 2 : 0);
        }
        if (!(++saved & 32767) && budget.progress) budget.progress(budget.visited + saved);
        if (!memo[depth].emplace(key, id, budget.memoryLeft)) full = true;
        return id;
    }
};

template <int Words>
bool LayoutFilter::JointFilter::MineGraph::buildGraph(const Board::Geometry<Words> &geometry, const BoardState<Words> &boardState,
        const Constraints<Words> &constraints, const Cells<Words> &unknownCells, Cells<Words> &fixedMines,
        Buffers &placement, Result &result, SearchBudget &budget) {
    SearchBudget::Bytes &memoryLeft = budget.memoryLeft;
    constexpr int radius = windowRadius;
    constexpr int directions = 8; // 四种行列翻转，各扫描横向和纵向。
    const Board &board = geometry.board;
    const vector<Cells<Words>> &adjacent = geometry.adjacent();
    Buffers::Memo (&memo)[cells] = placement.memo;
    Buffers::ScanCell (&scans)[directions][cells] = placement.scans;
    Buffers::Level (&levels)[cells] = placement.levels;
    result.variableCount = unknownCells.popcount();
    const int minesLeft = constraints.remainingMines - (constraints.unknown & fixedMines).popcount();
    const int maxActive = minesLeft < 256 ? Buffers::maxActive : Buffers::maxActive - 1;

    const Cells<Words> hidden = Cells<Words>(board.cells) & ~boardState.revealed;
    const Cells<Words> hiddenSafeOrUnknown = hidden & ~fixedMines;
    const Cells<Words> boundary = geometry.neighborsOf(hiddenSafeOrUnknown);
    Cells<Words> keepCells = hiddenSafeOrUnknown | boundary;
    Cells<Words> pendingZeros;
    (boardState.revealed & boundary).forEachSetBit([&](int cell) {
        const int digit = constraints.digits[cell];
        if (!digit) pendingZeros.set(cell);
        else if ((adjacent[cell] & hidden).popcount() - digit >= 2)
            keepCells |= adjacent[cell] & fixedMines & ~boardState.flags;
    });
    // 部分已揭的零区可能借已揭零格连通，须保留接触未揭格的整个分量。
    while (pendingZeros.any()) {
        Cells<Words> next = geometry.neighborsOf(pendingZeros) & boardState.revealed & ~keepCells;
        pendingZeros = {};
        next.forEachSetBit([&](int cell) {
            if (!constraints.digits[cell]) pendingZeros.set(cell);
        });
        keepCells |= pendingZeros;
    }
    result.stepCount = keepCells.popcount();
    const int stepCount = result.stepCount;

    struct Order {
        bool outsideWindow;
        int width, work, direction;
        std::strong_ordering operator<=>(const Order &) const = default;
    } orders[directions];
    for (int direction = 0; direction < directions; ++direction) {
        Order &order = orders[direction];
        order = {false, 0, 0, direction};
        Buffers::ScanCell (&scan)[cells] = scans[direction];
        // 危险：rank 只写保留格；active 只使用本次扫描的区间及其终点。
        int rank[cells], active[cells + 1];
        std::fill_n(active, stepCount + 1, 0);
        int next = 0;
        keepCells.forEachSetBit([&](int cell) {
            const int y = direction & 1 ? board.rows - 1 - cell / board.cols : cell / board.cols;
            const int x = direction & 2 ? board.cols - 1 - cell % board.cols : cell % board.cols;
            const int at = direction & 4 ? x * board.rows + y : y * board.cols + x;
            if (stepCount == board.cells) {
                scan[at].cell = cell;
                rank[cell] = at;
            } else {
                scan[next].cell = cell;
                scan[next++].first = at;
            }
        });
        if (stepCount != board.cells) {
            std::sort(scan, scan + stepCount, [](const Buffers::ScanCell &a, const Buffers::ScanCell &b) {
                return a.first < b.first;
            });
            for (int i = 0; i < stepCount; ++i) rank[scan[i].cell] = i;
        }

        bool fits = true;
        if ((direction & 4 ? board.rows : board.cols) >= radius) {
            for (int i = 0; i < stepCount && fits; ++i) {
                (adjacent[scan[i].cell] & keepCells).forEachSetBit([&](int other) {
                    fits &= rank[other] - i <= radius;
                });
            }
        }
        if (!fits) {
            order.outsideWindow = true;
            continue;
        }

        for (int position = 0; position < stepCount; ++position) {
            const int cell = scan[position].cell;
            int first = position, last = position;
            (adjacent[cell] & hiddenSafeOrUnknown).forEachSetBit([&](int other) {
                first = std::min(first, rank[other]);
                last = std::max(last, rank[other]);
            });
            scan[position].first = first;
            scan[position].last = last;
            if (unknownCells.test(cell)) {
                ++active[first];
                --active[last + 1];
            }
        }
        for (int i = 0, n = 0; i < stepCount; ++i) {
            n += active[i];
            order.width = std::max(order.width, n);
            order.work += n * n;
        }
    }

    std::sort(orders, orders + directions);

    for (const Order &order : orders) {
        if (order.outsideWindow) break;
        const Buffers::ScanCell (&scan)[cells] = scans[order.direction];
        int rank[cells], unknown[cells], n = 0;
        for (int at = 0; at < stepCount; ++at) {
            rank[scan[at].cell] = at;
            if (unknownCells.test(scan[at].cell)) unknown[n++] = at;
        }
        std::sort(unknown, unknown + n, [&](int a, int b) {
            return scan[a].first != scan[b].first ? scan[a].first < scan[b].first : a < b;
        });
        // 危险：只读写本次扫描的区间及终点。
        unsigned int expires[cells + 1];
        std::fill_n(expires, stepCount + 1, 0U);
        unsigned int fixed = 0, live = 0;
        for (int i = 0; i < n; ++i) {
            const int at = unknown[i], when = scan[at].last + 1;
            if (when - at <= radius) expires[when] |= 1U << (radius + at - when);
            if (at <= radius) live |= 1U << (radius + at);
        }
        for (int j = 0; j <= radius && j < stepCount; ++j)
            if (fixedMines.test(scan[j].cell)) fixed |= 1U << (radius + j);
        for (int i = 0, v = 0; i < stepCount; ++i) {
            Step &step = result.steps[i];
            step = {};
            step.cell = scan[i].cell;
            step.digit = constraints.digits[step.cell];
            step.hiddenNeighbors = (adjacent[step.cell] & hidden).popcount();
            step.flagged = boardState.flags.test(step.cell);
            (adjacent[step.cell] & keepCells).forEachSetBit([&](int other) {
                const int distance = rank[other] - i;
                step.neighbors |= 1U << (radius + distance);
            });
            step.fixedMines = fixed;
            step.live = live &= ~expires[i];
            fixed >>= 1;
            live >>= 1;
            const int upcoming = i + radius + 1;
            if (upcoming < stepCount) {
                const int cell = scan[upcoming].cell;
                fixed |= (unsigned int)fixedMines.test(cell) << (2 * radius);
                live |= (unsigned int)unknownCells.test(cell) << (2 * radius);
            }
            int uses[radius]{};
            for (unsigned int bits = step.live & ((1U << radius) - 1); bits; bits &= bits - 1) {
                const int bit = std::countr_zero(bits), j = i + bit - radius;
                (adjacent[scan[j].cell] & hiddenSafeOrUnknown).forEachSetBit([&](int other) {
                    const int pos = rank[other];
                    if (pos >= i) uses[bit] |= 1U << (pos - i);
                });
            }
            for (int bit = 0; bit < radius; ++bit) {
                if (!uses[bit]) continue;
                unsigned int group = 1U << bit;
                for (int other = bit + 1; other < radius; ++other) {
                    if (uses[other] != uses[bit]) continue;
                    group |= 1U << other;
                    uses[other] = 0;
                }
                if ((group & (group - 1)) != 0) step.groups[step.groupCount++] = group;
            }
            for (; v < n && scan[unknown[v]].first == i; ++v) {
                result.variables[v] = {scan[unknown[v]].cell, (unsigned char)(radius + unknown[v] - i)};
            }
            step.variableEnd = v;
        }

        int demand[cells], remaining[cells];
        // 危险：place 只读写前 n 个参与雷位决策的格。
        unsigned char feasible[cells];
        std::fill_n(feasible, n, 0);
        std::fill_n(levels, n, Buffers::Level{});
        bool wide = false;
        for (int source = 0, e = 0; source < (int)constraints.equations.size && !wide; ++source) {
            const typename Constraints<Words>::Equation &equation = constraints.equations[source];
            const Cells<Words> pending = equation.unknown & unknownCells;
            if (!pending.any()) continue;
            demand[e] = equation.demand - (equation.unknown & fixedMines).popcount();
            remaining[e] = pending.popcount();
            int first = n, last = 0;
            for (int i = 0; i < n; ++i) {
                if (!pending.test(result.variables[i].cell)) continue;
                first = std::min(first, i);
                last = i;
                Buffers::Level &level = levels[i];
                level.used[level.usedCount++] = e;
            }
            for (int i = first + 1; i <= last; ++i) {
                Buffers::Level &level = levels[i];
                if (level.activeCount == maxActive) { wide = true; break; }
                level.active[level.activeCount++] = e;
            }
            ++e;
        }
        if (wide) continue;

        vector<Node> &nodes = result.nodes;
        if (!nodes.resize(2, memoryLeft)) return false;
        nodes[0] = {{0, 0}, 0};
        nodes[1] = {{0, 0}, 1};
        bool built;
        {
            Placement search{nodes, memo, levels, demand, remaining, feasible, n, budget, 0, false};
            result.root = search.add(0, minesLeft);
            budget.visited += search.saved;
            built = !search.full && result.root;
        }
        if (!built) {
            budget.release(nodes);
            continue;
        }

        Cells<Words> forced, newMines;
        for (int i = 0; i < n; ++i) {
            if (feasible[i] == 3) continue;
            const int cell = result.variables[i].cell;
            forced.set(cell);
            if (feasible[i] == 2) newMines.set(cell);
        }
        if (!forced.any()) return true;

        // 全体合法雷图都同值的格，只参与后续几何计算。
        fixedMines |= newMines;
        budget.release(nodes);
        return buildGraph(geometry, boardState, constraints, unknownCells & ~forced, fixedMines, placement, result, budget);
    }
    return false;
}

// 3BV 按相同雷位图前进，几何状态只需记连通分量。
struct LayoutFilter::JointFilter::MineGraph::Walk {
    using Buffers = Workspace::Measurement;
    using Edge = DecisionDiagram::Edge;
    using Cell = FrontierStep::Cell;
    const Result &mines;
    const Cells<8> &relevant;
    Buffers::Memo (&memo)[2 * cells];
    FrontierStep::Layer (&layers)[MineGraph::cells];
    FrontierStep::Pool &frontiers;
    DecisionDiagram &diagram;
    SearchBudget &budget;
    unsigned long long states;
    bool failed;

    Edge advance(int at, int variable, unsigned int pattern, unsigned int legal, unsigned int frontier) {
        if (!legal || failed || diagram.full) return {0, 0};
        const int stepCount = mines.stepCount;
        if (at == stepCount) return {1, 0};
        const Step &step = mines.steps[at];
        if (variable == step.variableEnd && !relevant.test(step.cell)) {
            const unsigned int carry = at + 1 < stepCount ? MineGraph().project(mines, at + 1, pattern) : 0;
            return advance(at + 1, variable, carry, legal, frontier);
        }
        constexpr int frontierOffset = windowBits + nodeIdBits;
        static_assert(frontierOffset + FrontierStep::stateIdBits <= std::numeric_limits<unsigned long long>::digits);
        const unsigned long long key = ((unsigned long long)frontier << frontierOffset) | ((unsigned long long)legal << windowBits) | pattern;
        FlatHashTable<unsigned long long, Edge> &layer = memo[at + variable];
        if (const Edge *cached = layer.find(key)) return *cached;
        if (!(++states & 32767) && budget.progress) budget.progress(budget.visited + states);

        Edge result;
        if (variable < step.variableEnd) {
            const Node &node = mines.nodes[legal];
            const Edge safe = advance(at, variable + 1, pattern, node.next[0], frontier);
            const Edge mine = advance(at, variable + 1, pattern | (1U << mines.variables[variable].windowBit), node.next[1], frontier);
            if (failed || diagram.full) return {0, 0};
            result = diagram.choice(variable, safe, mine);
        } else {
            const unsigned int bits = pattern | step.fixedMines;
            const Cell cell = bits & currentCellBit ? Cell::Passive
                : step.digit < unrevealedDigit ? (step.digit ? Cell::Number : Cell::Active)
                : bits & step.neighbors ? Cell::Number : Cell::Active;
            FrontierStep::Transition stepResult;
            if (!FrontierStep().next(frontier, cell, layers[at], frontiers, budget.memoryLeft, stepResult)) {
                failed = true;
                return {0, 0};
            }
            const unsigned int carry = at + 1 < stepCount ? MineGraph().project(mines, at + 1, pattern) : 0;
            result = advance(at + 1, variable, carry, legal, stepResult.state);
            if (result.node) result.value += stepResult.cost;
        }
        if (!failed && !diagram.full && !layer.emplace(key, result, budget.memoryLeft)) failed = true;
        return result;
    }
};

template <int Words>
bool LayoutFilter::JointFilter::MineGraph::measure(const Board::Geometry<Words> &geometry, const BoardState<Words> &boardState,
        const Constraints<Words> &constraints, const Result &mines, Measurement &result, SearchBudget &budget) {
    SearchBudget::Bytes &memoryLeft = budget.memoryLeft;
    using Buffers = Workspace::Measurement;
    Buffers &buffers = JointFilter().getWorkspace().measurement;
    Buffers::Memo (&memo)[2 * cells] = buffers.memo;
    FrontierStep::Layer (&layers)[MineGraph::cells] = buffers.layers;
    FrontierStep::Pool &frontiers = buffers.frontiers;
    DecisionDiagram::Tables &tables = buffers.tables;
    DecisionDiagram diagram{result.nodes, tables, memoryLeft, false};
    struct Cleanup {
        Buffers &buffers;
        SearchBudget &budget;
        int stepCount, variableCount;
        ~Cleanup() { buffers.release(stepCount, variableCount, budget); }
    } cleanup{buffers, budget, mines.stepCount, mines.variableCount};
    if (!frontiers.clear(memoryLeft)) return false;

    Cells<Words> shownZeros;
    boardState.revealed.forEachSetBit([&](int cell) {
        if (!constraints.digits[cell]) shownZeros.set(cell);
    });
    const Cells<Words> alreadyCovered = geometry.neighborsOf(shownZeros);
    const vector<Cells<Words>> &adjacent = geometry.adjacent();
    int knownBv = 0;
    boardState.revealed.forEachSetBit([&](int cell) {
        const int digit = constraints.digits[cell];
        if (digit && !alreadyCovered.test(cell) && (adjacent[cell] & ~boardState.revealed).popcount() == digit) ++knownBv;
    });

    Cells<8> relevant, active;
    for (int i = 0; i < mines.stepCount; ++i) {
        const Step &step = mines.steps[i];
        if (!step.digit) {
            shownZeros.reset(step.cell);
        } else if ((step.fixedMines & currentCellBit) ||
                   (step.digit < unrevealedDigit && (alreadyCovered.test(step.cell) || step.hiddenNeighbors == step.digit))) {
            continue;
        }
        relevant.set(step.cell);
        if (!step.digit || (step.digit == unrevealedDigit && !(step.fixedMines & step.neighbors))) active.set(step.cell);
    }
    // 完全已揭、与活跃区断开的零区仍各占一个 3BV。
    while (shownZeros.any()) {
        geometry.takeComponent(shownZeros);
        ++knownBv;
    }

    if (!FrontierStep().project(mines, relevant, active, false, layers)) return false;
    if (!diagram.clear()) return false;
    Walk walk{mines, relevant, memo, layers, frontiers, diagram, budget, 0, false};
    result.root = walk.advance(0, 0, 0, mines.root, 0);
    budget.visited += walk.states;
    if (walk.failed || diagram.full) return false;
    result.root.value += knownBv;
    return true;
}

void LayoutFilter::JointFilter::Workspace::Measurement::release(int stepCount, int variableCount, SearchBudget &budget) {
    budget.release(frontiers.states, frontiers.index);
    tables.release(budget);
    for (int i = 0; i < stepCount + variableCount; ++i) budget.release(memo[i]);
    for (int i = 0; i < stepCount; ++i) budget.release(layers[i].transitions);
}

void LayoutFilter::JointFilter::Workspace::Evaluation::releaseForwardScratch(SearchBudget &budget) {
    budget.release(layouts[0], layouts[1], sources, origins, layoutIndex);
}

void LayoutFilter::JointFilter::Workspace::Evaluation::release(int stepCount, SearchBudget &budget) {
    releaseForwardScratch(budget);
    compact.release();
    wide.release();
    for (vector<mss::size_t> &slots : index) budget.release(slots);
    for (int i = 0; i < stepCount; ++i) budget.release(layers[i].transitions);
    budget.release(frontiers.states, frontiers.index, clickNodes, steps);
    tables.release(budget);
}

bool LayoutFilter::JointFilter::Clicks::prepareScan(vector<Step> &steps, FrontierStep::Layer (&layers)[MineGraph::cells]) {
    Cells<8> active, relevant;
    // 雷位最后一个变量确定后，可以在同一步处理数字与点击费用。
    if (!steps.resize(mines.stepCount + mines.variableCount, budget.memoryLeft)) return false;
    int count = 0, variable = 0;
    for (int i = 0; i < mines.stepCount; ++i) {
        const MineGraph::Step &placement = mines.steps[i];
        const int cell = placement.cell, end = placement.variableEnd, hidden = placement.hiddenNeighbors;
        const bool shown = placement.digit < unrevealedDigit;
        const bool mine = (placement.fixedMines & MineGraph::currentCellBit) != 0;
        const int fixedNear = CountBits()(placement.fixedMines & placement.neighbors);
        const bool canChord = shown ? placement.digit && hidden - placement.digit >= 2
            : !mine && (!fixedNear || hidden - fixedNear >= 2);
        const bool settle = shown ? canChord : !(mine && placement.flagged);
        if (canChord) active.set(cell);
        if (settle) relevant.set(cell);
        const unsigned short index = i;
        if (variable == end && settle)
            steps[count++] = {index, index, 0, false, true};
        for (; variable < end; ++variable)
            steps[count++] = {index, index, (unsigned short)variable, true, settle && variable + 1 == end};
    }
    if (!FrontierStep().project(mines, relevant, active, true, layers)) return false;
    for (int i = 0; i + 1 < count; ++i) steps[i].projectThrough = steps[i + 1].scanIndex;
    if (count) steps[count - 1].projectThrough = mines.stepCount - 1;
    steps.resize(count);
    return true;
}

template <typename Word>
bool LayoutFilter::JointFilter::Clicks::solve(int spent, DecisionDiagram::Edge &clicks) {
    Evaluation &buffers = JointFilter().getWorkspace().evaluation;
    clicks = {0, 0};

    History<Word> &history = buffers.history<Word>();
    vector<Step> &steps = buffers.steps;
    vector<DecisionDiagram::Node> &clickNodes = buffers.clickNodes;
    DecisionDiagram::Tables &tables = buffers.tables;
    FrontierStep::Layer (&layers)[MineGraph::cells] = buffers.layers;
    FrontierStep::Pool &frontiers = buffers.frontiers;
    SearchBudget::Bytes &memoryLeft = budget.memoryLeft;
    DecisionDiagram output{clickNodes, tables, memoryLeft, false};
    if (!frontiers.clear(memoryLeft) || !output.clear()) return false;

    const DecisionDiagram::Edge bv = threeBV.root;
    if (!prepareScan(steps, layers)) return false;

    const int count = steps.size;
    history.forwardCount = count + 1;
    vector<Layout> (&layouts)[2] = buffers.layouts;
    vector<mss::size_t> &sources = buffers.sources, (&index)[2] = buffers.index;
    vector<Source> &origins = buffers.origins;
    vector<Visit<Word>> &pending = history.pending;
    FlatHashTable<Layout, mss::size_t, LayoutHash> &layoutIndex = buffers.layoutIndex;
    ForwardLevel<Word> &initial = history.forward[0];
    if (!layouts[0].push_back({0, mines.root, bv.node}, memoryLeft) ||
        !initial.groups.push_back({0, 1, bv.node, {}}, memoryLeft) ||
        !initial.visits.push_back({0, weights.bv * bv.value - weights.click * spent}, memoryLeft)) return false;

    for (int i = 0; i < count; ++i) {
        const Step &step = steps[i];
        ForwardLevel<Word> &from = history.forward[i], &to = history.forward[i + 1];
        vector<Layout> &after = layouts[(i + 1) & 1];
        if (!prepareMoves(step, layouts[i & 1], from.groups, after, sources, origins, layoutIndex)) return false;
        FrontierStep::Layer &layer = layers[step.scanIndex];
        const bool ok = step.resolvesCell ? advance<true>(from, to, after, sources, origins, layer, frontiers, index[0], pending)
                                          : advance<false>(from, to, after, sources, origins, layer, frontiers, index[0], pending);
        if (!ok) return false;
        // 倒推只为仍能达标的雷位重新生成点击转移。
        if (step.resolvesCell) budget.release(layer.transitions);
        if (budget.progress) budget.progress(budget.visited);
        if (!to.visits.size) return true;
    }
    budget.release(pending);
    buffers.releaseForwardScratch(budget);

    AnswerLevel<Word> (&answers)[2] = history.backward;
    ForwardLevel<Word> &last = history.forward[count];
    AnswerLevel<Word> &terminal = answers[count & 1];
    if (!terminal.answers.resize(last.visits.size, memoryLeft) || !terminal.ranges.resize(last.groups.size, memoryLeft)) return false;
    for (mss::size_t i = 0; i < (mss::size_t)last.visits.size; ++i) terminal.answers[i] = {last.visits[i], {1, 0}};
    for (mss::size_t i = 0; i < (mss::size_t)last.groups.size; ++i) {
        const Group &group = last.groups[i];
        terminal.ranges[i] = {group.begin, group.end, group.bv};
    }
    memoryLeft += last.visits.release() + last.groups.release();
    for (int i = count - 1; i >= 0; --i) {
        const Step &step = steps[i];
        ForwardLevel<Word> &from = history.forward[i];
        const AnswerLevel<Word> &tails = answers[(i + 1) & 1];
        AnswerLevel<Word> &heads = answers[i & 1];
        FrontierStep::Layer &layer = layers[step.scanIndex];
        const bool ok = step.resolvesCell ? restore<true>(step, from, tails, heads, layer, frontiers, index, output)
                                          : restore<false>(step, from, tails, heads, layer, frontiers, index, output);
        if (!ok) return false;
        memoryLeft += from.visits.release() + from.groups.release();
        if (step.resolvesCell) budget.release(layer.transitions);
        if (budget.progress) budget.progress(budget.visited);
        if (!heads.answers.size) return true;
    }
    history.forwardCount = 0; // 倒推已经逐层释放完，退出时无需再扫描正推层。
    clicks = answers[0].answers[0].clicks;
    return true;
}

bool LayoutFilter::JointFilter::Clicks::prepareMoves(const Step &step, const vector<Layout> &before, vector<Group> &groups, vector<Layout> &after,
                         vector<mss::size_t> &sources, vector<Source> &origins,
                         FlatHashTable<Layout, mss::size_t, LayoutHash> &layoutIndex) {
    const vector<DecisionDiagram::Node> &bvNodes = threeBV.nodes;
    const int bvWeight = weights.bv;
    SearchBudget::Bytes &memoryLeft = budget.memoryLeft;
    after.size = sources.size = 0;
    layoutIndex.clear();
    if (!origins.resize(before.size, memoryLeft)) return false;
    using Cell = FrontierStep::Cell;
    const MineGraph::Step &placement = mines.steps[step.scanIndex];
    const bool shown = placement.digit < unrevealedDigit, flagged = placement.flagged;
    const int branches = step.assignsMine ? 2 : 1;
    for (mss::size_t id = 0; id < (mss::size_t)before.size; ++id) {
        Group &group = groups[id];
        if (group.begin == group.end) continue;
        origins[id].countedForProgress = false;
        const Layout &layout = before[id];
        for (int bit = 0; bit < branches; ++bit) {
            Move &move = group.moves[bit];
            move = {};
            Layout next = layout;
            if (step.assignsMine) {
                next.legal = mines.nodes[layout.legal].next[bit];
                if (!next.legal) continue;
                const DecisionDiagram::Edge bv = DecisionDiagram::Edge{layout.bv, 0}.branch(bvNodes, step.variable, bit);
                next.bv = bv.node;
                if (!next.bv) continue;
                move.budgetGain = bvWeight * bv.value;
                next.pattern |= (unsigned int)bit << mines.variables[step.variable].windowBit;
            }
            move.maxFutureBudget = bvWeight * bvNodes[next.bv].maximum;
            if (step.resolvesCell) {
                const unsigned int bits = next.pattern | placement.fixedMines;
                if (bits & MineGraph::currentCellBit) move.withoutChord = flagged ? Cell::Passive : Cell::Mine;
                else {
                    move.unflagCost = flagged;
                    const int digit = shown ? placement.digit : CountBits()(bits & placement.neighbors);
                    move.withoutChord = shown ? Cell::Passive : digit ? Cell::Number : Cell::Active;
                    if (digit && placement.hiddenNeighbors - digit >= 2) move.withChord = shown ? Cell::RevealedCenter : Cell::Active;
                }
            }
            for (int at = step.scanIndex + 1; at <= step.projectThrough; ++at)
                next.pattern = MineGraph().project(mines, at, next.pattern);
            mss::size_t *destination = layoutIndex.getOrInsert(next, memoryLeft);
            if (!destination) return false;
            if (!*destination) {
                *destination = after.size + 1;
                if (!after.push_back(next, memoryLeft) || !sources.push_back(0, memoryLeft)) return false;
            }
            move.destination = *destination;
            mss::size_t &first = sources[*destination - 1];
            origins[id].previous[bit] = first;
            first = 2 * id + bit + 1;
        }
    }
    return true;
}

template <bool resolvesCell>
bool LayoutFilter::JointFilter::Clicks::choices(const Move &move, unsigned int state, int balance, FrontierStep::Layer &layer,
                     FrontierStep::Pool &pool, FrontierStep::Transition (&result)[2], int &count) {
    SearchBudget::Bytes &memoryLeft = budget.memoryLeft;
    const int clickWeight = weights.click;
    const int available = balance + move.maxFutureBudget;
    if (available < 0) {
        count = 0;
        return true;
    }
    if constexpr (!resolvesCell) {
        result[0] = {state, 0};
        count = 1;
        return true;
    }
    FrontierStep geometry;
    if (!geometry.next(state, move.withoutChord, layer, pool, memoryLeft, result[0])) return false;
    count = 1;
    if (move.withChord != FrontierStep::Cell::Passive && available >= clickWeight * (1 + move.unflagCost)) {
        FrontierStep::Transition take;
        if (!geometry.next(state, move.withChord, layer, pool, memoryLeft, take)) return false;
        ++take.cost;
        if (result[0].state == take.state) result[0].cost = std::min(result[0].cost, take.cost);
        else result[count++] = take;
    }
    int kept = 0;
    for (int i = 0; i < count; ++i) {
        const int charge = result[i].cost + move.unflagCost;
        if (clickWeight * charge <= available) result[kept++] = {result[i].state, charge};
    }
    count = kept;
    return true;
}

template <bool resolvesCell, typename Word>
bool LayoutFilter::JointFilter::Clicks::advance(const ForwardLevel<Word> &from, ForwardLevel<Word> &to, const vector<Layout> &layouts,
                      const vector<mss::size_t> &sources, vector<Source> &origins, FrontierStep::Layer &layer,
                      FrontierStep::Pool &frontiers, vector<mss::size_t> &index, vector<Visit<Word>> &pending) {
    const int clickWeight = weights.click;
    SearchBudget::Bytes &memoryLeft = budget.memoryLeft;
    pending.size = 0;
    if (!to.groups.resize(layouts.size, memoryLeft)) return false;
    std::fill_n(index.data, index.size, 0);
    for (mss::size_t id = 0; id < (mss::size_t)layouts.size; ++id) {
        const mss::size_t begin = pending.size;
        for (mss::size_t link = sources[id]; link; ) {
            const mss::size_t source = (link - 1) / 2;
            const int bit = (link - 1) & 1;
            const Group &group = from.groups[source];
            const Move &move = group.moves[bit];
            Source &origin = origins[source];
            link = origin.previous[bit];
            // 同一个前驱可以分向两种雷位；进度只在第一次处理它时计数。
            const bool count = !origin.countedForProgress;
            origin.countedForProgress = true;
            for (mss::size_t at = group.begin; at < group.end; ++at) {
                if (!(at & 32767) && budget.progress) budget.progress(budget.visited);
                const Visit<Word> visit = from.visits[at];
                const int balance = visit.balance() + move.budgetGain;
                FrontierStep::Transition next[2];
                int n;
                if (!choices<resolvesCell>(move, visit.geometry(), balance, layer, frontiers, next, n)) return false;
                budget.visited += count;
                for (int i = 0; i < n; ++i) {
                    const unsigned int state = next[i].state;
                    if (state >= index.size) {
                        const int old = index.size;
                        if (!index.resize(frontiers.states.size, memoryLeft)) return false;
                        std::fill(index.data + old, index.data + index.size, 0);
                    }
                    const int remaining = balance - clickWeight * next[i].cost;
                    mss::size_t &slot = index[state];
                    // 当前雷位独占 [begin, end)，前一个雷位写下的编号均已过期。
                    if (slot <= begin) {
                        if (!pending.push_back({state, remaining}, memoryLeft)) return false;
                        slot = pending.size;
                    } else if (remaining > pending[slot - 1].balance()) pending[slot - 1] = {state, remaining};
                }
            }
        }
        const mss::size_t end = pending.size;
        to.groups[id] = {begin, end, layouts[id].bv, {}};
    }
    // 各层共用扩容缓冲。留给倒推的数组按本层实际到达的状态数分配。
    if (!to.visits.resize(pending.size, memoryLeft)) return false;
    std::copy_n(pending.data, pending.size, to.visits.data);
    return true;
}

template <bool resolvesCell, typename Word>
bool LayoutFilter::JointFilter::Clicks::restore(const Step &step, const ForwardLevel<Word> &from, const AnswerLevel<Word> &tails,
                      AnswerLevel<Word> &heads, FrontierStep::Layer &layer, FrontierStep::Pool &frontiers,
                      vector<mss::size_t> (&index)[2], DecisionDiagram &output) {
    SearchBudget::Bytes &memoryLeft = budget.memoryLeft;
    const vector<DecisionDiagram::Node> &bvNodes = threeBV.nodes;
    const int clickWeight = weights.click;
    const int branches = (step.assignsMine ? 2 : 1);
    for (int bit = 0; bit < branches; ++bit) {
        if (!index[bit].resize(frontiers.states.size, memoryLeft)) return false;
        std::fill_n(index[bit].data, index[bit].size, 0);
    }
    heads.answers.size = 0;
    if (!heads.ranges.resize(from.groups.size, memoryLeft)) return false;
    mss::size_t indexed[2]{};
    for (mss::size_t id = 0; id < (mss::size_t)from.groups.size; ++id) {
        const Group &group = from.groups[id];
        mss::size_t ranges[2]{};
        for (int bit = 0; bit < branches; ++bit) {
            const mss::size_t destination = group.moves[bit].destination;
            if (!destination) continue;
            const Range &range = tails.ranges[destination - 1];
            if (range.begin == range.end) continue;
            ranges[bit] = destination;
            if (indexed[bit] == destination) continue;
            indexed[bit] = destination;
            for (mss::size_t i = range.begin; i < range.end; ++i) index[bit][tails.answers[i].visit.geometry()] = i + 1;
        }
        const mss::size_t begin = heads.answers.size;
        if (ranges[0] || ranges[1]) {
            for (mss::size_t at = group.begin; at < group.end; ++at) {
                if (!(at & 32767) && budget.progress) budget.progress(budget.visited);
                const Visit<Word> visit = from.visits[at];
                DecisionDiagram::Edge edges[2]{};
                for (int bit = 0; bit < branches; ++bit) {
                    if (!ranges[bit]) continue;
                    const Range &target = tails.ranges[ranges[bit] - 1];
                    const Move &move = group.moves[bit];
                    const int balance = visit.balance() + move.budgetGain;
                    FrontierStep::Transition next[2];
                    int n;
                    if (!choices<resolvesCell>(move, visit.geometry(), balance, layer, frontiers, next, n)) return false;
                    for (int i = 0; i < n; ++i) {
                        const mss::size_t slot = index[bit][next[i].state];
                        if (slot <= target.begin || slot > target.end) continue;
                        const Answer<Word> &answer = tails.answers[slot - 1];
                        DecisionDiagram::Edge edge = answer.clicks;
                        const int remainingBalance = balance - clickWeight * next[i].cost;
                        // 正推只保留最大余额。由余额更小的前驱进入时，重新筛选衔接的雷图。
                        if (remainingBalance < answer.visit.balance()) edge = output.within(edge, bvNodes, {target.bv, 0}, remainingBalance, weights);
                        if (edge.node) {
                            edge.value += next[i].cost;
                            edges[bit] = output.minimum(edges[bit], edge);
                        }
                    }
                }
                const DecisionDiagram::Edge edge = step.assignsMine ? output.choice(step.variable, edges[0], edges[1]) : edges[0];
                if (output.full || (edge.node && !heads.answers.push_back({visit, edge}, memoryLeft))) return false;
            }
        }
        const mss::size_t end = heads.answers.size;
        heads.ranges[id] = {begin, end, group.bv};
    }
    return true;
}

template <int Words>
void LayoutFilter::JointFilter::Clicks::collect(int variable, unsigned int legal, DecisionDiagram::Edge bv, DecisionDiagram::Edge clicks,
        Cells<Words> layout, const vector<DecisionDiagram::Node> &clickNodes, vector<LayoutFilter::Layout<Words>> &matches) {
    if (!legal || !clicks.node) return;
    if (variable == mines.variableCount) {
        matches.push_back({layout, bv.value, clicks.value});
        return;
    }
    const int cell = mines.variables[variable].cell;
    const MineGraph::Node &node = mines.nodes[legal];
    collect(variable + 1, node.next[0], bv.branch(threeBV.nodes, variable, false),
            clicks.branch(clickNodes, variable, false), layout, clickNodes, matches);
    layout.set(cell);
    collect(variable + 1, node.next[1], bv.branch(threeBV.nodes, variable, true),
            clicks.branch(clickNodes, variable, true), layout, clickNodes, matches);
}

bool LayoutFilter::JointFilter::FrontierStep::State::operator==(const State &other) const {
    // 未使用的尾部始终保持为零，允许按固定长度比较。
    return reachable == other.reachable && count == other.count && (!count || std::memcmp(terms, other.terms, sizeof(terms)) == 0);
}

unsigned long long LayoutFilter::JointFilter::FrontierStep::State::hash() const {
    unsigned long long value = reachable;
    for (int i = 0; i < count; ++i) value = (value ^ terms[i]) * 0x9e3779b185ebca87ULL;
    return value ^ (value >> 32);
}

bool LayoutFilter::JointFilter::FrontierStep::Pool::clear(SearchBudget::Bytes &memoryLeft) {
    if (!states.resize(1, memoryLeft)) return false;
    states[0] = {};
    index.clear();
    return index.emplace(states[0], 0, memoryLeft);
}

bool LayoutFilter::JointFilter::FrontierStep::project(const MineGraph::Result &mines, const Cells<8> &relevant,
        const Cells<8> &active, bool useRevealedCenters, Layer (&layers)[MineGraph::cells]) {
    int rank[MineGraph::cells];
    for (int i = 0, count = 0; i < mines.stepCount; ++i)
        rank[i] = relevant.test(mines.steps[i].cell) ? count++ : -1; // 跳过此格，不占几何状态的接触位。
    // 倒序保留后续最近的已揭中心，位置按参与几何计算的格编号。
    unsigned int revealed = 0;
    for (int i = mines.stepCount - 1; i >= 0; --i) {
        Layer &layer = layers[i];
        layer.transitions.size = 0;
        if (rank[i] < 0) continue;
        layer.contacts = layer.activations = 0;
        layer.revealedCenters = revealed;
        const bool opened = useRevealedCenters && mines.steps[i].digit < unrevealedDigit;
        revealed = ((revealed << 1) | opened) & contactMask;
        const unsigned int future = mines.steps[i].neighbors >> (MineGraph::windowRadius + 1);
        for (unsigned int bits = future; bits; bits &= bits - 1) {
            const int other = i + 1 + std::countr_zero(bits);
            if (rank[other] < 0) continue;
            const int offset = rank[other] - rank[i] - 1;
            if (offset >= contactBits) return false;
            layer.contacts |= 1U << offset;
            if (active.test(mines.steps[other].cell)) layer.activations |= 1U << offset;
        }
    }
    return true;
}

bool LayoutFilter::JointFilter::FrontierStep::compute(unsigned int id, Cell cell, Layer &layer, Pool &pool,
                                            SearchBudget::Bytes &memoryLeft, Transition &result) {
    const bool active = cell == Cell::Active || cell == Cell::RevealedCenter;
    State out;
    int cost;
    if (!advance(pool.states[id], active ? layer.contacts : layer.activations, cell, layer.revealedCenters, out, cost)) return false;
    unsigned int next;
    if (const unsigned int *known = pool.index.find(out)) next = *known;
    else {
        next = pool.states.size;
        // 转移记录的低 24 位保存几何状态编号加 1。
        if (next >= stateIdMask || !pool.states.push_back(out, memoryLeft) || !pool.index.emplace(out, next, memoryLeft)) return false;
    }
    vector<unsigned int> &transitions = layer.transitions;
    const int at = id * cellKinds + (int)cell;
    if (at >= (int)transitions.size) {
        const int start = transitions.size;
        if (!transitions.resize(at + 1, memoryLeft)) return false;
        std::fill(transitions.data + start, transitions.data + transitions.size, 0);
    }
    transitions[at] = (next + 1) | ((unsigned int)cost << stateIdBits);
    result = {next, cost};
    return true;
}

bool LayoutFilter::JointFilter::FrontierStep::advance(const State &state, unsigned int future, Cell cell, unsigned int revealedCenters, State &out, int &charge) {
    const bool active = cell == Cell::Active || cell == Cell::RevealedCenter;
    if (!state.count && !state.reachable) {
        charge = 0;
        if (cell == Cell::RevealedCenter) out.reachable = future & ~revealedCenters;
        else if (cell != Cell::Passive) {
            if (future) {
                const int kind = cell == Cell::Mine ? mineTerm
                    : cell == Cell::Number || !(future & ~revealedCenters) ? numberTerm : 0;
                out.terms[out.count++] = future | kind;
            } else charge = cell != Cell::Mine;
        }
        return true;
    }
    const bool reached = state.reachable & 1;
    bool touched = reached;
    unsigned int reachable = state.reachable >> 1;
    charge = 0;
    int connect = future, count = 0;
    // 危险：只读本步写入的前 count 项。当前格最多新增一项，化简后再检查容量。
    int terms[maxTerms + 1];
    for (int i = 0; i < state.count; ++i) {
        const int term = state.terms[i];
        const int kind = term & ~contactMask, rest = (term & contactMask) >> 1;
        const bool meets = term & 1;
        if (!kind && meets) touched = true;
        if (active && meets) {
            if (!kind) connect |= rest;
            if (kind == mineTerm) ++charge;
        } else if (rest) terms[count++] = kind | rest;
        else if (kind != mineTerm) ++charge;
    }

    if (active) {
        if (reached || cell == Cell::RevealedCenter) reachable |= connect;
        else if (connect) terms[count++] = connect;
        else ++charge;
    } else if (cell == Cell::Number) {
        if (!touched) {
            if (future) terms[count++] = numberTerm | future;
            else ++charge;
        }
    } else if (cell == Cell::Mine) {
        if (touched) ++charge;
        else if (future) terms[count++] = mineTerm | future;
    }

    for (int i = 0; i < count; ++i) {
        const int set = terms[i];
        if (set >= numberTerm) continue;
        // 激活任一接触格后，当前分量可并入能够接触同一个格的分量。
        if ((set & ~(reachable | revealedCenters)) == 0) {
            terms[i] |= numberTerm;
            continue;
        }
        for (int j = 0; j < count; ++j) {
            const int other = terms[j];
            if (other >= numberTerm || (set == other && i <= j) || (set & ~other)) continue;
            terms[i] |= numberTerm;
            break;
        }
    }

    out.reachable = reachable & ~revealedCenters;
    out.count = 0;
    // 接触集合相同时，选用任一中心就付旗费，否则付单开费，两种情况都只花一次点击。
    for (int i = 0; i < count; ++i) {
        if (terms[i] < numberTerm || terms[i] >= mineTerm) continue;
        for (int j = 0; j < count; ++j) {
            if (terms[j] != (terms[i] ^ (numberTerm | mineTerm))) continue;
            terms[j] = terms[i] = 0;
            ++charge;
            break;
        }
    }
    for (int i = 0; i < count; ++i) {
        if (!terms[i]) continue;
        if (out.count == maxTerms) return false;
        out.terms[out.count++] = terms[i];
    }
    if (out.count > 1) std::sort(out.terms, out.terms + out.count);
    return true;
}

unsigned long long LayoutFilter::JointFilter::DecisionDiagram::KeyHash::operator()(const Key &key) const {
    const unsigned long long pair = ((unsigned long long)key.low.node << 32) | key.high.node;
    return splitmix64(pair ^ (key.low.value * 0x9e3779b97f4a7c15ULL) ^ (key.high.value * 0xd1b54a32d192ed03ULL) ^ key.variable);
}

void LayoutFilter::JointFilter::DecisionDiagram::Tables::release(SearchBudget &budget) {
    budget.release(index, minima, limits);
}

bool LayoutFilter::JointFilter::DecisionDiagram::clear() {
    if (!nodes.resize(2, memoryLeft)) return false;
    nodes[0] = {{{0, 0}, {0, 0}}, MineGraph::cells, 0, 0};
    nodes[1] = {{{1, 0}, {1, 0}}, MineGraph::cells, 0, 0};
    tables.index.clear();
    tables.minima.clear();
    tables.limits.clear();
    full = false;
    return true;
}

LayoutFilter::JointFilter::DecisionDiagram::Edge LayoutFilter::JointFilter::DecisionDiagram::choice(int variable, Edge safe, Edge mine) {
    if (safe == mine) return safe;
    if (full) return {0, 0};
    const int common = !safe.node ? mine.value : !mine.node ? safe.value : std::min(safe.value, mine.value);
    if (safe.node) safe.value -= common;
    if (mine.node) mine.value -= common;
    const Key key{safe, mine, variable};
    FlatHashTable<Key, unsigned int, KeyHash> &index = tables.index;
    if (const unsigned int *known = index.find(key)) return {*known, common};
    const int minimum = !safe.node ? mine.value + nodes[mine.node].minimum
        : !mine.node ? safe.value + nodes[safe.node].minimum
        : std::min(safe.value + nodes[safe.node].minimum, mine.value + nodes[mine.node].minimum);
    const int maximum = std::max(safe.value + nodes[safe.node].maximum, mine.value + nodes[mine.node].maximum);
    const unsigned int id = nodes.size;
    if (nodes.size > std::numeric_limits<unsigned int>::max() ||
            !nodes.push_back({{safe, mine}, variable, minimum, maximum}, memoryLeft)
            || !index.emplace(key, id, memoryLeft)) {
        full = true;
        return {0, 0};
    }
    return {id, common};
}

// 两个操作都提取边权后对归一化的节点配对。最小值共用本图，预算筛选的右图是 3BV。
template <bool filter>
LayoutFilter::JointFilter::DecisionDiagram::Edge LayoutFilter::JointFilter::DecisionDiagram::apply(Edge a, Edge b, const vector<Node> &right, int balance, Weights weights) {
    int offset;
    if constexpr (filter) {
        if (!a.node || !b.node) return {0, 0};
        const Node &clicks = nodes[a.node], &bv = right[b.node];
        balance += weights.bv * b.value - weights.click * a.value;
        if (balance + weights.bv * bv.maximum < weights.click * clicks.minimum) return {0, 0};
        if (balance + weights.bv * bv.minimum >= weights.click * clicks.maximum) return a;
        offset = a.value;
        a.value = b.value = 0;
    } else {
        if (!a.node) return b;
        if (!b.node || (a.node == b.node && a.value <= b.value)) return a;
        if (a.node == b.node) return b;
        if (a.node > b.node) std::swap(a, b);
        offset = std::min(a.value, b.value);
        a.value -= offset;
        b.value -= offset;
    }
    if (full) return {0, 0};

    const Key key{a, b, balance};
    FlatHashTable<Key, Edge, KeyHash> &cache = filter ? tables.limits : tables.minima;
    Edge result;
    if (const Edge *found = cache.find(key)) result = *found;
    else {
        const int variable = std::min(nodes[a.node].variable, right[b.node].variable);
        const Edge safe = apply<filter>(a.branch(nodes, variable, false), b.branch(right, variable, false), right, balance, weights);
        const Edge mine = apply<filter>(a.branch(nodes, variable, true), b.branch(right, variable, true), right, balance, weights);
        result = choice(variable, safe, mine);
        if (!full && cache.size() < operationCacheLimit) cache.emplace(key, result, memoryLeft);
    }
    if (result.node) result.value += offset;
    return result;
}

template <int Words>
LayoutFilter::JointFilter::Result LayoutFilter::JointFilter::select(const Board::Geometry<Words> &geometry, const BoardState<Words> &boardState,
        int spent, const Constraints<Words> &constraints, const Config &config,
        vector<LayoutFilter::Layout<Words>> &matches,
        const std::function<void(const unsigned long long &)> &progress) {
    Workspace &workspace = getWorkspace();
    MineGraph::Buffers &placement = workspace.placement;
    MineGraph::Result &graph = workspace.graph;
    MineGraph::Measurement &threeBV = workspace.threeBV;
    Workspace::Evaluation &evaluation = workspace.evaluation;
    const Board &board = geometry.board;
    const int safeCells = board.cells - board.mines;
    const int percent = std::min(config.minThrPPercent, 100 * safeCells + 1);
    const int divisor = std::gcd(percent, 100);
    const DecisionDiagram::Weights weights{100 / divisor, percent / divisor};
    SearchBudget budget{std::min<unsigned long long>(config.jointMemoryBytes, UINTPTR_MAX), 0, progress};
    unsigned long long legal;
    {
        // 输出排序另用存储，先释放联合筛选的决策图。
        struct Cleanup {
            vector<MineGraph::Node> &mineNodes;
            vector<DecisionDiagram::Node> &bvNodes;
            ~Cleanup() {
                mineNodes.release();
                bvNodes.release();
            }
        } cleanup{graph.nodes, threeBV.nodes};
        MineGraph graphBuilder;
        Cells<Words> fixedMines = constraints.fixedMines;
        if (!graphBuilder.buildGraph(geometry, boardState, constraints, constraints.unknown, fixedMines, placement, graph, budget)) return {false, 0, budget.visited};
        if (progress) progress(budget.visited);
        if (!graphBuilder.measure(geometry, boardState, constraints, graph, threeBV, budget)) return {false, 0, budget.visited};
        if (progress) progress(budget.visited);
        legal = graph.nodes[graph.root].count;

        const DecisionDiagram::Edge bv = threeBV.root;
        const int maxBv = bv.value + threeBV.nodes[bv.node].maximum;
        const long long initialCost = (long long)weights.click * spent;
        const long long maxBalance = (long long)weights.bv * maxBv - initialCost;
        if (maxBalance < 0) return {true, legal, budget.visited};
        if (!graph.stepCount) {
            matches.push_back({fixedMines, bv.value, 0});
            return {true, legal, budget.visited};
        }
        // 每个安全格最多承担单开、双击和撤旗各一次，每个雷至多补旗一次。
        // 正推丢弃即使加上后续最大 3BV 收入也已超支的状态，因此也可用剩余收入约束负余额。
        const int maxClicks = 3 * safeCells + board.mines;
        const long long minBalance = std::max((long long)weights.bv * bv.value - initialCost - (long long)weights.click * maxClicks,
                                             -(long long)weights.bv * maxBv);
        const int compactBias = Workspace::Evaluation::Visit<unsigned int>::balanceBias;
        const int wideBias = Workspace::Evaluation::Visit<unsigned long long>::balanceBias;
        if (minBalance < -wideBias || maxBalance >= wideBias) return {false, 0, budget.visited};
        struct CleanupEvaluation {
            Workspace::Evaluation &evaluation;
            SearchBudget &budget;
            int stepCount;
            ~CleanupEvaluation() { evaluation.release(stepCount, budget); }
        } cleanupEvaluation{evaluation, budget, graph.stepCount};
        Clicks clicks{graph, threeBV, weights, budget};
        DecisionDiagram::Edge minimum;
        const bool completed = minBalance >= -compactBias && maxBalance < compactBias
            ? clicks.solve<unsigned int>(spent, minimum) : clicks.solve<unsigned long long>(spent, minimum);
        if (!completed) return {false, 0, budget.visited};
        clicks.collect(0, graph.root, bv, minimum, fixedMines, evaluation.clickNodes, matches);
    }
    return {true, legal, budget.visited};
}

template LayoutFilter::JointFilter::Result LayoutFilter::JointFilter::select<2>(
    const Board::Geometry<2> &, const BoardState<2> &, int, const Constraints<2> &, const Config &,
    vector<Layout<2>> &, const std::function<void(const unsigned long long &)> &);
template LayoutFilter::JointFilter::Result LayoutFilter::JointFilter::select<4>(
    const Board::Geometry<4> &, const BoardState<4> &, int, const Constraints<4> &, const Config &,
    vector<Layout<4>> &, const std::function<void(const unsigned long long &)> &);
template LayoutFilter::JointFilter::Result LayoutFilter::JointFilter::select<8>(
    const Board::Geometry<8> &, const BoardState<8> &, int, const Constraints<8> &, const Config &,
    vector<Layout<8>> &, const std::function<void(const unsigned long long &)> &);

} // 命名空间 mss::thrp
