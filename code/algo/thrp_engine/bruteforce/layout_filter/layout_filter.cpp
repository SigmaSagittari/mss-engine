#include "algo/thrp_engine/bruteforce/layout_filter/layout_filter.h"

#include "algo/thrp_engine/dom/dom.h"
#include "core/compiler.h"
#include "core/datastructure/span.h"
#include <algorithm>
#include <compare>
#include <bit>
#include <limits>
#include <numeric>
#include "core/datastructure/flat_hashtable.h"
#include "core/datastructure/vector_pool.h"

namespace mss::thrp {

// 从已知观测建立雷位约束，并按固定顺序枚举或排列合法雷图。
struct LayoutFilter::Constraints {
    static constexpr std::uint8_t unrevealedDigit = 9; // digits 中所有未揭格共用此标记，包括已知雷和已知安全格。

    template <int Words> struct Result {
        struct Equation {
            Cells<Words> unknown; // 同一揭示数字周围仍待定的格子，按盘面格号置位。
            std::uint8_t demand; // 扣除邻域中已知雷后，这些待定格必须含有的雷数。
        };

        Cells<Words> fixedMines; // 含输入指定及推理确定的雷位。
        Cells<Words> unknown; // 全盘待定格集合，包含不与已揭数字相邻的待定格。
        int remainingMines; // unknown 中必须放置的雷数。
        vector<std::uint8_t> digits; // 按格号保存观测数字或 unrevealedDigit。
        vector<int> cells; // unknown 中每个格恰出现一次，顺序决定枚举及雷图排序。
        vector<Equation> equations; // 仍有待定邻格的已揭数字施加的雷数约束。
    };

    // geometry 和 basic 对应同一有解 board，结果拥有方程、变量顺序和揭示数字。
    template <int Words> Result<Words> build(const Board::Geometry<Words> &geometry, const probability::ObservedBoard::Result &board,
                                            const probability::Basic::Result &basic);
    // layouts 全部满足 constraints。按 cells 的变量顺序及先空后雷的分支顺序原地排序，不改变每张雷图的余击或 3BV。
    template <int Words> void sort(const Result<Words> &constraints, vector<Layout<Words>> &layouts);

    template <int Words> struct Workspace;
};

// 在 9×9 盘面同时筛选雷图和可达到目标的点击方案。
struct LayoutFilter::JointFilter {
    struct Result {
        bool completed; // 超出内存或状态表示容量时为假，调用方改用逐盘筛选。
        unsigned long long legal; // 仅筛完时有效，为筛选前的合法摆法总数。
        unsigned long long visited; // 本次联合筛选处理的中间状态数，中途回退时保留。
    };

    // geometry、boardState、constraints 来自同一有解的 9×9 盘面。spent 是已付点击，门槛为正整数百分数。
    // memoryBytes 为状态表与求解缓冲的分配上限，须为正。扩容时同时计入新旧缓冲。
    // matches 由调用方清空，完成时按约束枚举顺序写入达标雷图，允许零张。中途停止时不写雷图。
    // progress 收到截至该时刻的 visited；回调和输入借用至返回，回调中不能重入联合筛选。
    Result select(const Board::Geometry<2> &geometry, const BoardState<2> &boardState, int spent,
                  const Constraints::Result<2> &constraints, int minThrPPercent, unsigned long long memoryBytes,
                  vector<Layout<2>> &matches, const std::function<void(const unsigned long long &)> &progress = {});

    struct Workspace;
    struct SearchBudget;
    struct MineGraph;
    struct FrontierStep;
    struct DecisionDiagram;
    struct Clicks;
};

template <int Words> struct LayoutFilter::Constraints::Workspace {
    struct Ranked {
        Cells<Words> order;
        Layout<Words> layout;
    };

    vector<Ranked> sorted;
};

struct LayoutFilter::JointFilter::SearchBudget {
    using Bytes = std::uint64_t; // 类型须和核心容器的内存扣减接口一致。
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
    enum { side = 9, cells = side * side };
    static constexpr int windowRadius = side + 1;
    static constexpr int windowBits = 2 * windowRadius + 1;
    static constexpr unsigned int currentCellBit = 1U << windowRadius;
    static constexpr int unrevealedDigit = Constraints::unrevealedDigit;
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
        std::uint8_t cell;
        std::uint8_t variableEnd; // 扫描这个格之前需要决定 [0, variableEnd) 的待分配格。
        std::uint8_t digit; // 0～8 为已揭数字，9 为尚未揭开。
        // 最多 windowRadius / 2 组，每组至少含两个已经扫过的位置。
        unsigned int groups[windowRadius / 2];
        std::uint8_t groupCount;
    };

    struct Variable {
        std::uint8_t cell;
        std::uint8_t windowBit;
    };

    struct Result {
        Cells<2> fixedMines;
        vector<Node> nodes;
        unsigned int root;
        Step steps[cells];
        Variable variables[cells];
        int variableCount;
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

    // 资源不足时返回 false。成功时 result 持有全部决策及其合法雷图数。
    bool build(const Board::Geometry<2> &geometry, const Constraints::Result<2> &constraints, Result &result, SearchBudget &budget);

    struct Measurement {
        vector<DecisionDiagram::Node> nodes;
        DecisionDiagram::Edge root; // 引用 nodes 的节点编号，重建决策图后失效。
    };

    bool measure(const Board::Geometry<2> &geometry, const Result &mines, Measurement &result, SearchBudget &budget);

  private:
    struct Placement;
    struct Walk;
    bool buildGraph(const Board::Geometry<2> &geometry, const Constraints::Result<2> &constraints,
                    const Cells<2> &unknownCells, Result &result, SearchBudget &budget);
};

struct LayoutFilter::JointFilter::FrontierStep {
    enum class Cell : std::uint8_t { Passive, Number, Mine, Active, RevealedCenter };

    static constexpr int cellKinds = (int)Cell::RevealedCenter + 1;
    static constexpr int contactBits = MineGraph::side + 1;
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
        std::uint8_t count;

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

    // scan 按几何顺序排列。保留的格在 relevant 中，只有 active 中的格能激活接触集合。
    bool project(const Board::Geometry<2> &geometry, const MineGraph::Step (&scan)[MineGraph::cells], const Cells<2> &relevant, const Cells<2> &active, const Cells<2> &opened, Layer (&layers)[MineGraph::cells]);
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

struct LayoutFilter::JointFilter::Workspace {
    struct Placement {
        using Memo = FlatHashTable<unsigned long long, unsigned int>;
        struct ScanCell {
            std::uint8_t cell, first, last;
        };
        // 键留 8 位给剩余总雷数，剩下 56 位容纳 14 个约束余额。每个待定格最多在八个邻格的方程里出现。
        static constexpr int demandBits = 4, maxActive = 14;
        struct Level {
            std::uint8_t active[maxActive], used[8];
            int activeCount, usedCount;
        };

        Memo memo[MineGraph::cells];
        ScanCell scans[8 * MineGraph::cells];
        Level levels[MineGraph::cells];
    } placement;

    struct Measurement {
        using Memo = FlatHashTable<unsigned long long, DecisionDiagram::Edge>;

        Memo memo[2 * MineGraph::cells];
        FrontierStep::Layer layers[MineGraph::cells];
        FrontierStep::Pool frontiers;
        DecisionDiagram::Tables tables;

        void release(int memoCount, SearchBudget &budget);
    } measurement;

    struct Evaluation {
        struct Step {
            std::uint8_t scanIndex, projectThrough, hiddenNeighbors;
            std::uint8_t variable; // 仅 assignsMine 为真时使用。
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
            // 预算差在 ±71 个 3BV 内，每个 3BV 占 1 个预算单位时用 8 位，其余用 16 位。
            static constexpr int balanceBits = sizeof(Word) == sizeof(unsigned int) ? 8 : 16;
            static constexpr int balanceBias = 1 << (balanceBits - 1);
            Word word;

            Visit(unsigned int geometry, int balance) : word(geometry | ((Word)(balance + balanceBias) << FrontierStep::stateIdBits)) {}
            unsigned int geometry() const { return word & FrontierStep::stateIdMask; }
            int balance() const { return (int)(word >> FrontierStep::stateIdBits) - balanceBias; }
        };
        struct Move {
            mss::size_t destination; // 下一层分组索引加 1，0 表示没有可行后缀。
            unsigned short budgetGain, maxFutureBudget;
            FrontierStep::Cell withoutChord, withChord; // withChord 为 Passive 时没有双击分支。
            std::uint8_t unflagCost;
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
        void release(SearchBudget &budget);
    } evaluation;

    MineGraph::Result graph;
    MineGraph::Measurement threeBV;

    void release() {
        graph.nodes.release();
        threeBV.nodes.release();
    }
};

struct LayoutFilter::JointFilter::Clicks {
    const Board::Geometry<2> &geometry;
    const BoardState<2> &boardState;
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

    template <typename Word> bool solve(int spent, vector<thrp::Layout<2>> &matches);

  private:
    void collect(int variable, unsigned int legal, DecisionDiagram::Edge bv, DecisionDiagram::Edge clicks,
                 Cells<2> layout, const vector<DecisionDiagram::Node> &clickNodes, vector<thrp::Layout<2>> &matches);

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

template <int Words> struct LayoutFilter::Enumeration {
    struct Buffers {
        struct Balance { int demand, remaining; };
        struct Variable { int count; int equations[8]; };

        // 危险：复用数组时省去整盘清零。enumerate 按本次变量和方程数量填充有效前缀。
        Variable vars[Words * 64];
        Balance equations[Words * 64];
    };

    const Board::Geometry<Words> &geometry;
    const BoardState<Words> &boardState;
    int spent, percent;
    LayoutFilter::Result<Words> &result;
    const std::function<void(const LayoutStatistics &)> &publish;
    unsigned long long examined;

    void evaluate(const Cells<Words> &mines);
    void enumerate(const typename Constraints::Result<Words> &constraints);
    void place(span<const int> cells, int depth, int minesLeft, Cells<Words> &mines,
               span<const typename Buffers::Variable> vars, span<typename Buffers::Balance> equations);
    void report() const {
        if (publish) publish({examined, result.layouts.size, result.domCalls, result.nodes});
    }
    int threeBV(const Cells<Words> &mines) const;
};

template <int Words> struct LayoutFilter::Workspace {
    typename Enumeration<Words>::Buffers enumeration;
};

template <> struct LayoutFilter::Workspace<2> {
    Enumeration<2>::Buffers enumeration;
    Constraints::Workspace<2> constraints;
    JointFilter::Workspace joint;
};

template <int Words> MSS_NOINLINE LayoutFilter::Workspace<Words> &LayoutFilter::getWorkspace() {
    static thread_local Workspace<Words> workspace;
    return workspace;
}

template <int Words>
LayoutFilter::Constraints::Result<Words> LayoutFilter::Constraints::build(const Board::Geometry<Words> &geometry, const probability::ObservedBoard::Result &board,
        const probability::Basic::Result &basic) {
    const int n = geometry.board.cells;
    Result<Words> result;
    result.digits.resize(n);
    int degree[Words * 64]{};
    for (int cell = 0; cell < n; ++cell) {
        const probability::Basic::Mark mark = basic.marks[0][cell];
        const probability::ObservedBoard::CellState state = board.cells[0][cell];
        result.digits[cell] = probability::ObservedBoard().isNumber(state) ? probability::ObservedBoard().numberValue(state) : unrevealedDigit;
        if (mark == probability::Basic::Mark::F) result.fixedMines.set(cell);
        if (mark == probability::Basic::Mark::H || mark == probability::Basic::Mark::T) {
            result.unknown.set(cell);
            result.cells.push_back(cell);
        }
    }
    result.remainingMines = board.totalMines - basic.mineSum;
    const vector<Cells<Words>> &adjacent = geometry.adjacent();
    for (int cell = 0; cell < n; ++cell) {
        const int digit = result.digits[cell];
        if (digit == unrevealedDigit) continue;
        const Cells<Words> unknown = adjacent[cell] & result.unknown;
        if (!unknown.any()) continue;
        result.equations.push_back({unknown, (std::uint8_t)(digit - (adjacent[cell] & result.fixedMines).popcount())});
        unknown.forEachSetBit([&](int other) { ++degree[other]; });
    }
    if (result.cells.size > 1)
        std::sort(result.cells.data, result.cells.data + result.cells.size, [&](int a, int b) { return degree[a] != degree[b] ? degree[a] > degree[b] : a < b; });
    return result;
}

template <int Words> void LayoutFilter::Constraints::sort(const Result<Words> &constraints, vector<Layout<Words>> &layouts) {
    if (layouts.size < 2) return;
    Workspace<Words> &workspace = LayoutFilter().getWorkspace<Words>().constraints;
    int bit[Words * 64];
    const int cellCount = constraints.cells.size;
    for (int i = 0; i < cellCount; ++i) bit[constraints.cells[i]] = cellCount - 1 - i;
    vector<typename Workspace<Words>::Ranked> &sorted = workspace.sorted;
    sorted.resize(layouts.size);
    std::transform(layouts.data, layouts.data + layouts.size, sorted.data, [&](const Layout<Words> &layout) {
        Cells<Words> order;
        (layout.mines & constraints.unknown).forEachSetBit([&](int cell) { order.set(bit[cell]); });
        return typename Workspace<Words>::Ranked{order, layout};
    });
    std::sort(sorted.data, sorted.data + sorted.size, [](const typename Workspace<Words>::Ranked &a, const typename Workspace<Words>::Ranked &b) {
        for (int word = Words - 1; word >= 0; --word)
            if (a.order.word(word) != b.order.word(word)) return a.order.word(word) < b.order.word(word);
        return false;
    });
    std::transform(sorted.data, sorted.data + sorted.size, layouts.data, [](const typename Workspace<Words>::Ranked &entry) {
        return entry.layout;
    });
}

bool LayoutFilter::JointFilter::MineGraph::build(const Board::Geometry<2> &geometry, const Constraints::Result<2> &constraints, Result &result, SearchBudget &budget) {
    Workspace &workspace = LayoutFilter().getWorkspace<2>().joint;
    using Buffers = Workspace::Placement;
    struct Cleanup {
        Buffers::Memo (&memo)[MineGraph::cells];
        int count;
        SearchBudget &budget;
        ~Cleanup() {
            for (int i = 0; i < count; ++i) budget.release(memo[i]);
        }
    } cleanup{workspace.placement.memo, (int)constraints.cells.size, budget};
    result.fixedMines = constraints.fixedMines;
    return buildGraph(geometry, constraints, constraints.unknown, result, budget);
}

struct LayoutFilter::JointFilter::MineGraph::Placement {
    using Buffers = Workspace::Placement;
    vector<Node> &nodes;
    Buffers::Memo (&memo)[cells];
    const Buffers::Level (&levels)[cells];
    int (&demand)[cells], (&remaining)[cells];
    std::uint8_t (&feasible)[cells];
    int n;
    SearchBudget &budget;
    unsigned long long saved;
    bool full;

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
        const span<const std::uint8_t> used{level.used, level.usedCount};
        for (int e : used) {
            canBeSafe &= --remaining[e] >= demand[e];
            canBeMine &= demand[e] > 0;
        }
        const unsigned int safe = canBeSafe ? add(depth + 1, minesLeft) : 0;
        unsigned int mine = 0;
        if (canBeMine) {
            for (int e : used) --demand[e];
            mine = add(depth + 1, minesLeft - 1);
        }
        for (int e : used) {
            ++remaining[e];
            demand[e] += canBeMine;
        }
        if (full) return 0;
        unsigned int id = 0;
        if (safe || mine) {
            id = nodes.size;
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

bool LayoutFilter::JointFilter::MineGraph::buildGraph(const Board::Geometry<2> &geometry, const Constraints::Result<2> &constraints,
                           const Cells<2> &unknownCells, Result &result, SearchBudget &budget) {
    SearchBudget::Bytes &memoryLeft = budget.memoryLeft;
    constexpr int radius = windowRadius;
    const span<const Cells<2>> adjacent{geometry.adjacent().data, geometry.board.cells};
    Workspace &workspace = LayoutFilter().getWorkspace<2>().joint;
    using Buffers = Workspace::Placement;
    Buffers::Memo (&memo)[cells] = workspace.placement.memo;
    Buffers::ScanCell (&scans)[8 * cells] = workspace.placement.scans;
    Buffers::Level (&levels)[cells] = workspace.placement.levels;
    result.variableCount = unknownCells.popcount();
    const int minesLeft = constraints.remainingMines - (constraints.unknown & result.fixedMines).popcount();

    // 扫描区间和等价分组也依赖已知安全但未揭开的格。
    Cells<2> hiddenSafeOrUnknown;
    for (int cell = 0; cell < cells; ++cell)
        if (constraints.digits[cell] == unrevealedDigit) hiddenSafeOrUnknown.set(cell);
    hiddenSafeOrUnknown &= ~result.fixedMines;

    constexpr int directions = 8; // 四种行列翻转，各扫描横向和纵向。
    struct Order {
        int width, work, direction;
        std::strong_ordering operator<=>(const Order &) const = default;
    } orders[directions];
    for (int direction = 0; direction < directions; ++direction) {
        Order &order = orders[direction];
        const span<Buffers::ScanCell> scan{scans + direction * cells, cells};
        int rank[cells], active[cells + 1]{};
        for (int cell = 0; cell < cells; ++cell) {
            const int y = direction & 1 ? side - 1 - cell / side : cell / side;
            const int x = direction & 2 ? side - 1 - cell % side : cell % side;
            const int at = direction & 4 ? x * side + y : y * side + x;
            scan[at].cell = cell;
            rank[cell] = at;
        }
        for (int position = 0; position < cells; ++position) {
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
        order = {0, 0, direction};
        for (int i = 0, n = 0; i < cells; ++i) {
            n += active[i];
            order.width = std::max(order.width, n);
            order.work += n * n;
        }
    }

    std::sort(orders, orders + directions);

    for (const Order &order : orders) {
        const span<const Buffers::ScanCell> scan{scans + order.direction * cells, cells};
        int rank[cells], unknown[cells], n = 0;
        for (int at = 0; at < cells; ++at) {
            rank[scan[at].cell] = at;
            if (unknownCells.test(scan[at].cell)) unknown[n++] = at;
        }
        std::sort(unknown, unknown + n, [&](int a, int b) {
            return scan[a].first != scan[b].first ? scan[a].first < scan[b].first : a < b;
        });
        unsigned int expires[cells + 1]{}, fixed = 0, live = 0;
        for (int i = 0; i < n; ++i) {
            const int at = unknown[i], when = scan[at].last + 1;
            if (when - at <= radius) expires[when] |= 1U << (radius + at - when);
            if (at <= radius) live |= 1U << (radius + at);
        }
        for (int j = 0; j <= radius; ++j)
            if (result.fixedMines.test(scan[j].cell)) fixed |= 1U << (radius + j);
        for (int i = 0, v = 0; i < cells; ++i) {
            Step &step = result.steps[i];
            step = {};
            step.cell = scan[i].cell;
            step.digit = constraints.digits[step.cell];
            adjacent[step.cell].forEachSetBit([&](int other) {
                const int distance = rank[other] - i;
                step.neighbors |= 1U << (radius + distance);
            });
            step.fixedMines = fixed;
            step.live = live &= ~expires[i];
            fixed >>= 1;
            live >>= 1;
            const int upcoming = i + radius + 1;
            if (upcoming < cells) {
                const int cell = scan[upcoming].cell;
                fixed |= (unsigned int)result.fixedMines.test(cell) << (2 * radius);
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
                result.variables[v] = {scan[unknown[v]].cell, (std::uint8_t)(radius + unknown[v] - i)};
            }
            step.variableEnd = v;
        }

        int demand[cells], remaining[cells];
        std::uint8_t feasible[cells]{};
        std::fill_n(levels, n, Buffers::Level{});
        bool wide = false;
        for (int source = 0, e = 0; source < (int)constraints.equations.size && !wide; ++source) {
            const Constraints::Result<2>::Equation &equation = constraints.equations[source];
            const Cells<2> pending = equation.unknown & unknownCells;
            if (!pending.any()) continue;
            demand[e] = equation.demand - (equation.unknown & result.fixedMines).popcount();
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
                if (level.activeCount == Buffers::maxActive) { wide = true; break; }
                level.active[level.activeCount++] = e;
            }
            ++e;
        }
        if (wide) continue;

        for (int i = 0; i < n; ++i) memo[i].clear();
        vector<Node> &nodes = result.nodes;
        if (!nodes.resize(2, memoryLeft)) return false;
        nodes[0] = {{0, 0}, 0};
        nodes[1] = {{0, 0}, 1};
        Placement search{nodes, memo, levels, demand, remaining, feasible, n, budget, 0, false};
        result.root = search.add(0, minesLeft);
        budget.visited += search.saved;
        if (search.full || !result.root) continue;

        Cells<2> forced, newMines;
        for (int i = 0; i < n; ++i) {
            if (feasible[i] == 3) continue;
            const int cell = result.variables[i].cell;
            forced.set(cell);
            if (feasible[i] == 2) newMines.set(cell);
        }
        if (!forced.any()) return true;

        // 全体合法雷图都同值的格，只参与后续几何计算。
        result.fixedMines |= newMines;
        return buildGraph(geometry, constraints, unknownCells & ~forced, result, budget);
    }
    return false;
}

// 3BV 按相同雷位图前进，几何状态只需记连通分量。
struct LayoutFilter::JointFilter::MineGraph::Walk {
    using Buffers = Workspace::Measurement;
    using Edge = DecisionDiagram::Edge;
    using Cell = FrontierStep::Cell;
    const Result &mines;
    const Cells<2> &relevant;
    Buffers::Memo (&memo)[2 * cells];
    FrontierStep::Layer (&layers)[MineGraph::cells];
    FrontierStep::Pool &frontiers;
    DecisionDiagram &diagram;
    SearchBudget &budget;
    unsigned long long states;
    bool failed;

    Edge advance(int at, int variable, unsigned int pattern, unsigned int legal, unsigned int frontier) {
        if (!legal || failed || diagram.full) return {0, 0};
        if (at == cells) return {1, 0};
        const Step &step = mines.steps[at];
        const unsigned int carry = variable == step.variableEnd && at + 1 < cells ? MineGraph().project(mines, at + 1, pattern) : 0;
        if (variable == step.variableEnd && !relevant.test(step.cell)) return advance(at + 1, variable, carry, legal, frontier);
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
            result = advance(at + 1, variable, carry, legal, stepResult.state);
            if (result.node) result.value += stepResult.cost;
        }
        if (!failed && !diagram.full && !layer.emplace(key, result, budget.memoryLeft)) failed = true;
        return result;
    }
};

bool LayoutFilter::JointFilter::MineGraph::measure(const Board::Geometry<2> &geometry, const Result &mines, Measurement &result, SearchBudget &budget) {
    SearchBudget::Bytes &memoryLeft = budget.memoryLeft;
    Workspace &workspace = LayoutFilter().getWorkspace<2>().joint;
    using Buffers = Workspace::Measurement;
    Buffers::Memo (&memo)[2 * cells] = workspace.measurement.memo;
    FrontierStep::Layer (&layers)[MineGraph::cells] = workspace.measurement.layers;
    FrontierStep::Pool &frontiers = workspace.measurement.frontiers;
    DecisionDiagram::Tables &tables = workspace.measurement.tables;
    DecisionDiagram diagram{result.nodes, tables, memoryLeft, false};
    struct Cleanup {
        Buffers &buffers;
        SearchBudget &budget;
        int memoCount;
        ~Cleanup() { buffers.release(memoCount, budget); }
    } cleanup{workspace.measurement, budget, cells + (int)mines.variableCount};
    if (!frontiers.clear(memoryLeft)) return false;
    Cells<2> shown, shownZeros, alreadyCovered, relevant, active;
    const span<const Cells<2>> adjacent{geometry.adjacent().data, geometry.board.cells};
    for (int i = 0; i < cells; ++i) {
        const Step &step = mines.steps[i];
        if (step.digit < unrevealedDigit) shown.set(step.cell);
        if (!step.digit) {
            shownZeros.set(step.cell);
            alreadyCovered |= adjacent[step.cell];
        }
    }
    const bool partial = (alreadyCovered & ~shown).any();
    int knownBv = 0;
    while (!partial && shownZeros.any()) {
        geometry.takeComponent(shownZeros);
        ++knownBv;
    }
    for (int i = 0; i < cells; ++i) {
        const Step &step = mines.steps[i];
        if ((step.fixedMines & currentCellBit) || (!partial && !step.digit)) continue;
        if (step.digit > 0 && step.digit < unrevealedDigit) {
            if (alreadyCovered.test(step.cell)) continue;
            if ((adjacent[step.cell] & ~shown).popcount() == step.digit) {
                ++knownBv;
                continue;
            }
        }
        relevant.set(step.cell);
        if (!step.digit || (step.digit == unrevealedDigit && !(step.fixedMines & step.neighbors))) active.set(step.cell);
    }
    FrontierStep frontierStep;
    if (!frontierStep.project(geometry, mines.steps, relevant, active, {}, layers)) return false;
    if (!diagram.clear()) return false;
    Walk walk{mines, relevant, memo, layers, frontiers, diagram, budget, 0, false};
    result.root = walk.advance(0, 0, 0, mines.root, 0);
    budget.visited += walk.states;
    if (walk.failed || diagram.full) return false;
    result.root.value += knownBv;
    return true;
}

void LayoutFilter::JointFilter::Workspace::Measurement::release(int memoCount, SearchBudget &budget) {
    budget.release(frontiers.states, frontiers.index);
    tables.release(budget);
    for (int i = 0; i < memoCount; ++i) budget.release(memo[i]);
    for (FrontierStep::Layer &layer : layers) budget.release(layer.transitions);
}

void LayoutFilter::JointFilter::Workspace::Evaluation::releaseForwardScratch(SearchBudget &budget) {
    budget.release(layouts[0], layouts[1], sources, origins, layoutIndex);
}

void LayoutFilter::JointFilter::Workspace::Evaluation::release(SearchBudget &budget) {
    releaseForwardScratch(budget);
    compact.release();
    wide.release();
    for (vector<mss::size_t> &slots : index) budget.release(slots);
    for (FrontierStep::Layer &layer : layers) budget.release(layer.transitions);
    budget.release(frontiers.states, frontiers.index, clickNodes);
    tables.release(budget);
}

bool LayoutFilter::JointFilter::Clicks::prepareScan(vector<Step> &steps, FrontierStep::Layer (&layers)[MineGraph::cells]) {
    Cells<2> active, relevant;
    // 雷位最后一个变量确定后，可以在同一步处理数字与点击费用。
    steps.resize(MineGraph::cells + mines.variableCount);
    int count = 0, variable = 0;
    for (int i = 0; i < MineGraph::cells; ++i) {
        const MineGraph::Step &placement = mines.steps[i];
        const int cell = placement.cell, end = placement.variableEnd;
        const int hidden = (geometry.adjacent()[cell] & ~boardState.revealed).popcount();
        const bool shown = placement.digit < MineGraph::unrevealedDigit;
        const bool mine = (placement.fixedMines & MineGraph::currentCellBit) != 0;
        const int fixedNear = CountBits()(placement.fixedMines & placement.neighbors);
        const bool canChord = shown ? placement.digit && hidden - placement.digit >= 2
            : !mine && (!fixedNear || hidden - fixedNear >= 2);
        const bool settle = shown ? canChord : !(mine && boardState.flags.test(cell));
        if (canChord) active.set(cell);
        if (settle) relevant.set(cell);
        const std::uint8_t index = i, covered = hidden;
        if (variable == end && settle)
            steps[count++] = {index, index, covered, 0, false, true};
        for (; variable < end; ++variable)
            steps[count++] = {index, index, covered, (std::uint8_t)variable, true, settle && variable + 1 == end};
    }
    if (!FrontierStep().project(geometry, mines.steps, relevant, active, boardState.revealed, layers)) return false;
    for (int i = 0; i + 1 < count; ++i) steps[i].projectThrough = steps[i + 1].scanIndex;
    if (count) steps[count - 1].projectThrough = MineGraph::cells - 1;
    steps.resize(count);
    return true;
}

template <typename Word>
bool LayoutFilter::JointFilter::Clicks::solve(int spent, vector<thrp::Layout<2>> &matches) {
    Workspace &workspace = LayoutFilter().getWorkspace<2>().joint;
    Evaluation &buffers = workspace.evaluation;
    struct Cleanup {
        Evaluation &buffers;
        SearchBudget &budget;
        ~Cleanup() { buffers.release(budget); }
    } cleanup{buffers, budget};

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
    if (weights.bv * (bv.value + threeBV.nodes[bv.node].maximum) < weights.click * spent) return true;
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
    const DecisionDiagram::Edge clicks = answers[0].answers[0].clicks;
    collect(0, mines.root, bv, clicks, mines.fixedMines, clickNodes, matches);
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
    const bool shown = placement.digit < MineGraph::unrevealedDigit, flagged = boardState.flags.test(placement.cell);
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
                    if (digit && step.hiddenNeighbors - digit >= 2) move.withChord = shown ? Cell::RevealedCenter : Cell::Active;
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

void LayoutFilter::JointFilter::Clicks::collect(int variable, unsigned int legal, DecisionDiagram::Edge bv, DecisionDiagram::Edge clicks,
        Cells<2> layout, const vector<DecisionDiagram::Node> &clickNodes, vector<thrp::Layout<2>> &matches) {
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

bool LayoutFilter::JointFilter::FrontierStep::project(const Board::Geometry<2> &geometry, const MineGraph::Step (&scan)[MineGraph::cells], const Cells<2> &relevant, const Cells<2> &active, const Cells<2> &opened, Layer (&layers)[MineGraph::cells]) {
    int rank[MineGraph::cells];
    for (int i = 0, count = 0; i < MineGraph::cells; ++i)
        if (relevant.test(scan[i].cell)) rank[scan[i].cell] = count++;
    const span<const Cells<2>> adjacent{geometry.adjacent().data, geometry.board.cells};
    // 倒序保留后续最近的已揭中心，位置按参与几何计算的格编号。
    unsigned int revealed = 0;
    for (int i = MineGraph::cells - 1; i >= 0; --i) {
        Layer &layer = layers[i];
        layer.transitions.size = 0;
        if (!relevant.test(scan[i].cell)) continue;
        layer.contacts = layer.activations = 0;
        layer.revealedCenters = revealed;
        revealed = ((revealed << 1) | opened.test(scan[i].cell)) & contactMask;
        const int at = rank[scan[i].cell];
        bool fits = true;
        (adjacent[scan[i].cell] & relevant).forEachSetBit([&](int cell) {
            const int offset = rank[cell] - at - 1;
            if (offset < 0) return;
            if (offset >= contactBits) { fits = false; return; }
            layer.contacts |= 1U << offset;
            if (active.test(cell)) layer.activations |= 1U << offset;
        });
        if (!fits) return false;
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

LayoutFilter::JointFilter::Result LayoutFilter::JointFilter::select(const Board::Geometry<2> &geometry, const BoardState<2> &boardState, int spent,
        const Constraints::Result<2> &constraints, int minThrPPercent,
        unsigned long long memoryBytes, vector<Layout<2>> &matches,
        const std::function<void(const unsigned long long &)> &progress) {
    Workspace &workspace = LayoutFilter().getWorkspace<2>().joint;
    MineGraph::Result &graph = workspace.graph;
    MineGraph::Measurement &threeBV = workspace.threeBV;
    const int percent = std::min(minThrPPercent, 100 * (geometry.board.cells - geometry.board.mines) + 1);
    const int divisor = std::gcd(percent, 100);
    const DecisionDiagram::Weights weights{100 / divisor, percent / divisor};
    SearchBudget budget{std::min<unsigned long long>(memoryBytes, UINTPTR_MAX), 0, progress};
    unsigned long long legal;
    {
        // 输出排序另用存储，先释放联合筛选的决策图。
        struct Cleanup {
            Workspace &workspace;
            ~Cleanup() { workspace.release(); }
        } cleanup{workspace};
        MineGraph graphBuilder;
        if (!graphBuilder.build(geometry, constraints, graph, budget)) return {false, 0, budget.visited};
        if (progress) progress(budget.visited);
        if (!graphBuilder.measure(geometry, graph, threeBV, budget)) return {false, 0, budget.visited};
        if (progress) progress(budget.visited);
        Clicks clicks{geometry, boardState, graph, threeBV, weights, budget};
        const bool completed = weights.bv == 1 ? clicks.solve<unsigned int>(spent, matches) : clicks.solve<unsigned long long>(spent, matches);
        if (!completed) return {false, 0, budget.visited};
        legal = graph.nodes[graph.root].count;
    }
    Constraints().sort(constraints, matches);
    return {true, legal, budget.visited};
}

template <int Words> int LayoutFilter::Enumeration<Words>::threeBV(const Cells<Words> &mines) const {
    const int cells = geometry.board.cells;
    Cells<Words> zeros = Cells<Words>(cells) & ~(mines | geometry.neighborsOf(mines));
    Cells<Words> covered = mines | zeros;
    int count = 0;
    while (zeros.any()) {
        covered |= geometry.takeComponent(zeros).neighbors;
        ++count;
    }
    return count + cells - covered.popcount();
}

template <int Words>
void LayoutFilter::Enumeration<Words>::evaluate(const Cells<Words> &mines) {
    ++examined;
    const int bv = threeBV(mines);
    const int budget = 100 * bv / percent - spent;
    if (budget >= 0) {
        const ThrPDom::Result dom = ThrPDom().minimum(geometry.board, mines, boardState, budget);
        result.domCalls += dom.checkedExactly();
        if (dom.found()) result.layouts.push_back({mines, bv, dom.clicks});
    }
    if ((examined & 511) == 0) report();
}

template <int Words>
void LayoutFilter::Enumeration<Words>::place(span<const int> cells, int depth, int minesLeft, Cells<Words> &mines,
        span<const typename Buffers::Variable> vars, span<typename Buffers::Balance> equations) {
    if (depth == cells.size) {
        evaluate(mines);
        return;
    }
    const typename Buffers::Variable &var = vars[depth];
    const span<const int> used{var.equations, var.count};
    bool canSkip = minesLeft < cells.size - depth, canTake = minesLeft > 0;
    for (int e : used) {
        canSkip &= --equations[e].remaining >= equations[e].demand;
        canTake &= equations[e].demand > 0;
    }
    if (canSkip) place(cells, depth + 1, minesLeft, mines, vars, equations);
    if (canTake) {
        mines.set(cells[depth]);
        for (int e : used) --equations[e].demand;
        place(cells, depth + 1, minesLeft - 1, mines, vars, equations);
        mines.reset(cells[depth]);
    }
    for (int e : used) {
        ++equations[e].remaining;
        equations[e].demand += canTake;
    }
}

template <int Words>
void LayoutFilter::Enumeration<Words>::enumerate(const typename Constraints::Result<Words> &constraints) {
    // 变量和方程各最多一盘格数，枚举结束后丢弃各方程的余额。
    Buffers &workspace = LayoutFilter().getWorkspace<Words>().enumeration;
    const int count = constraints.cells.size;
    int byCell[Words * 64];
    for (int i = 0; i < count; ++i) {
        byCell[constraints.cells[i]] = i;
        workspace.vars[i].count = 0;
    }
    for (int e = 0; e < (int)constraints.equations.size; ++e) {
        const typename Constraints::Result<Words>::Equation &source = constraints.equations[e];
        workspace.equations[e] = {source.demand, source.unknown.popcount()};
        source.unknown.forEachSetBit([&](int cell) {
            typename Buffers::Variable &var = workspace.vars[byCell[cell]];
            var.equations[var.count++] = e;
        });
    }
    Cells<Words> mines = constraints.fixedMines;
    place({constraints.cells.data, count}, 0, constraints.remainingMines, mines, {workspace.vars, count}, {workspace.equations, (int)constraints.equations.size});
}

template <int Words>
void LayoutFilter::select(const Board::Geometry<Words> &geometry, const BoardState<Words> &boardState, int spent,
        const probability::ObservedBoard::Result &observed, const probability::Basic::Result &basic, int minThrPPercent, unsigned long long jointMemoryBytes,
        Result<Words> &result, const std::function<void(const LayoutStatistics &)> &progress) {
    const Board &board = geometry.board;
    vector<Layout<Words>> &matches = result.layouts;
    matches.size = result.domCalls = result.nodes = 0;
    if (spent > 100 * (board.cells - board.mines) / minThrPPercent) return;

    const typename Constraints::Result<Words> constraints = Constraints().build(geometry, observed, basic);
    Enumeration<Words> scan{geometry, boardState, spent, minThrPPercent, result, progress, 0};
    if constexpr (Words == 2) {
        if (board.rows == 9 && board.cols == 9 && jointMemoryBytes) {
            std::function<void(const unsigned long long &)> notifyNodes;
            if (progress) notifyNodes = [&](const unsigned long long &nodes) { progress({0, 0, 0, nodes}); };
            const JointFilter::Result joint = JointFilter().select(geometry, boardState, spent, constraints,
                minThrPPercent, jointMemoryBytes, matches, notifyNodes);
            result.nodes = joint.visited;
            if (joint.completed) {
                if (progress) progress({joint.legal, matches.size, 0, result.nodes});
                return;
            }
        }
    }

    scan.enumerate(constraints);
    scan.report();
}

template void LayoutFilter::select<2>(const Board::Geometry<2> &, const BoardState<2> &, int,
    const probability::ObservedBoard::Result &, const probability::Basic::Result &, int, unsigned long long, Result<2> &, const std::function<void(const LayoutStatistics &)> &);
template void LayoutFilter::select<4>(const Board::Geometry<4> &, const BoardState<4> &, int,
    const probability::ObservedBoard::Result &, const probability::Basic::Result &, int, unsigned long long, Result<4> &, const std::function<void(const LayoutStatistics &)> &);
template void LayoutFilter::select<8>(const Board::Geometry<8> &, const BoardState<8> &, int,
    const probability::ObservedBoard::Result &, const probability::Basic::Result &, int, unsigned long long, Result<8> &, const std::function<void(const LayoutStatistics &)> &);

} // 命名空间 mss::thrp
