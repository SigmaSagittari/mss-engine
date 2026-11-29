#include "algo/thrp_engine/bruteforce/layout_filter/joint_filter.h"

#include <algorithm>
#include <bit>
#include <limits>
#include <numeric>
#include <vector>

#include "core/datastructure/flat_hashtable.h"
#include "core/datastructure/vector_pool.h"

namespace mss {

struct ThrPJointFilter::Weights {
    int bv, click;
};

struct ThrPJointFilter::MineGraph {
    static constexpr int windowRadius = side + 1;
    static constexpr int windowBits = 2 * windowRadius + 1;
    static constexpr unsigned currentCellBit = 1U << windowRadius;
    static constexpr int unrevealedDigit = 9;
    static constexpr int nodeIdBits = 19;
    static constexpr std::uint32_t maxNode = (1U << nodeIdBits) - 1;

    struct Node {
        std::uint32_t next[2]; // 0 表示无合法后缀，1 表示已决定全部雷位。
        std::uint64_t count;
    };

    struct Step {
        std::uint32_t neighbors;
        std::uint32_t fixedMines;
        std::uint32_t live;
        std::uint8_t cell;
        std::uint8_t variableEnd; // 扫描这个格之前需要决定 [0, variableEnd) 的待分配格。
        std::uint8_t digit; // 0～8 为已揭数字，9 为尚未揭开。
        // 切自 Result::groups，重建雷位图后失效。
        vectorPool<std::uint32_t>::vector groups;
    };

    struct Variable {
        std::uint8_t cell;
        std::uint8_t windowBit;
    };

    struct Result {
        ThrPCells<2> fixedMines;
        vector<Node> nodes;
        std::uint32_t root;
        vector<Step> steps;
        vector<Variable> variables;
        vectorPool<std::uint32_t> groups;

        void release();
    };

    // 同组雷位已经扫过，对后续每个格的数字有相同的贡献。
    std::uint32_t project(const Result &graph, int position, std::uint32_t previous) const {
        const Step &step = graph.steps[position];
        std::uint32_t pattern = (previous >> 1) & step.live;
        if (!step.groups.count) return pattern;
        for (std::uint32_t group : graph.groups.span(step.groups)) {
            const std::uint32_t old = pattern & group;
            if (!old || old == group) continue;
            std::uint32_t canonical = group;
            int remove = std::popcount(group ^ old);
            while (remove--) canonical ^= std::bit_floor(canonical);
            pattern ^= old ^ canonical;
        }
        return pattern;
    }

    // 资源不足时返回 false。成功时 result 持有全部决策及其合法雷图数。
    bool build(const ThrPGeometry<2> &geometry, const ThrPConstraints<2>::Result &constraints, Result &result, std::uint64_t &memoryLeft, std::uint64_t &visited, ThrPObserver<std::uint64_t> progress);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    bool buildGraph(const ThrPGeometry<2> &geometry, const ThrPConstraints<2>::Result &constraints, Result &result, std::uint64_t &memoryLeft, std::uint64_t &visited, ThrPObserver<std::uint64_t> progress);
};

struct ThrPJointFilter::FrontierStep {
    enum class Cell : std::uint8_t { Passive, Number, Mine, Active, RevealedCenter };

    static constexpr int cellKinds = (int)Cell::RevealedCenter + 1;
    static constexpr int contactBits = side + 1;
    static constexpr int contactMask = (1 << contactBits) - 1;
    static constexpr int numberTerm = 1 << contactBits;
    static constexpr int mineTerm = numberTerm << 1;
    static constexpr int maxTerms = 12; // 化简后超过容量时回退逐盘筛选。
    static constexpr int stateIdBits = 24;
    static constexpr std::uint32_t stateIdMask = (1U << stateIdBits) - 1;

    struct State {
        // 位 0 对应下一个参与几何计算的格。置位表示已启动的分量可到达该格。
        std::uint16_t reachable;
        // 低 contactBits 位记录后续接触格，高位区分连通块、待揭数字和待插旗的雷。
        std::uint16_t terms[maxTerms];
        std::uint8_t count;

        State() : reachable(0), terms{}, count(0) {}
        bool operator==(const State &other) const;
        std::size_t hash() const;
    };

    struct StateHash {
        std::size_t operator()(const State &state) const { return state.hash(); }
    };

    struct Pool {
        vector<State> states;
        FlatHashTable<State, std::uint32_t, StateHash> index;

        bool clear(std::uint64_t &memoryLeft);
    };

    struct Transition {
        std::uint32_t state;
        int cost;
    };

    struct Layer {
        // contacts 是后续邻格，activations 是其中可能展开的格。
        std::uint16_t contacts, activations, revealedCenters;
        vector<std::uint32_t> transitions;
    };

    // scan 按几何顺序排列。保留的格在 relevant 中，只有 active 中的格能激活接触集合。
    bool project(const ThrPGeometry<2> &geometry, const int *scan, const ThrPCells<2> &relevant, const ThrPCells<2> &active, const ThrPCells<2> &opened, Layer *layers);
    Transition next(std::uint32_t state, Cell cell, Layer &layer, Pool &pool, std::uint64_t &memoryLeft) {
        const std::size_t at = state * cellKinds + (int)cell;
        if (at < layer.transitions.size) {
            const std::uint32_t cached = layer.transitions[at];
            if (cached) return {(cached & stateIdMask) - 1, (int)(cached >> stateIdBits)};
        }
        return compute(state, cell, layer, pool, memoryLeft);
    }

  private:
    // 缓存命中只查表。合并编译后，保留未命中时的函数调用更快。
    __declspec(noinline) Transition compute(std::uint32_t state, Cell cell, Layer &layer, Pool &pool, std::uint64_t &memoryLeft);
    int advance(const State &state, std::uint16_t future, Cell cell, std::uint16_t revealedCenters, State &out);
};

struct ThrPJointFilter::DecisionDiagram {
    static constexpr std::size_t operationCacheLimit = 1U << 19;

    struct Edge {
        std::uint32_t node; // 0 无可行雷图，1 后缀取常数。
        int value; // 一份雷位分配的结果等于沿路径累加的边权。
        bool operator==(const Edge &) const = default;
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
        std::size_t operator()(const Key &key) const;
    };

    struct Tables {
        FlatHashTable<Key, std::uint32_t, KeyHash> index;
        // minima 按雷图取两个点击数函数的最小值，limits 按剩余预算筛选雷图。
        FlatHashTable<Key, Edge, KeyHash> minima, limits;

        std::uint64_t release();
    };

    struct Build {
        vector<Node> &nodes;
        Tables &tables;
        bool full;

        Build(vector<Node> &nodes, Tables &tables) : nodes(nodes), tables(tables), full(false) {}
        bool clear(std::uint64_t &memoryLeft);
    };

    Edge branch(const vector<Node> &nodes, Edge edge, int variable, bool mine) {
        const Node &node = nodes[edge.node];
        if (node.variable != variable) return edge;
        Edge next = node.branches[mine];
        if (next.node) next.value += edge.value;
        return next;
    }
    Edge choice(int variable, Edge safe, Edge mine, Build &build, std::uint64_t &memoryLeft) {
        return safe == mine ? safe : intern(variable, safe, mine, build, memoryLeft);
    }
    Edge minimum(Edge a, Edge b, Build &build, std::uint64_t &memoryLeft) {
        if (!a.node) return b;
        if (!b.node) return a;
        if (a.node == b.node) return a.value <= b.value ? a : b;
        return merge(a, b, build, memoryLeft);
    }
    Edge within(Edge clicks, const vector<Node> &threeBV, Edge bv, int allowance, Weights weights, Build &build, std::uint64_t &memoryLeft) {
        if (!clicks.node || !bv.node) return {0, 0};
        const Node &d = build.nodes[clicks.node], &b = threeBV[bv.node];
        const int balance = allowance + weights.bv * bv.value - weights.click * clicks.value;
        if (balance + weights.bv * b.maximum < weights.click * d.minimum) return {0, 0};
        if (balance + weights.bv * b.minimum >= weights.click * d.maximum) return clicks;
        return filter(clicks, threeBV, bv, balance, weights, build, memoryLeft);
    }

  private:
    // 分开编译时这三项从循环中调用。保留调用边界以维持百万雷图筛选性能。
    __declspec(noinline) Edge intern(int variable, Edge safe, Edge mine, Build &build, std::uint64_t &memoryLeft);
    __declspec(noinline) Edge merge(Edge a, Edge b, Build &build, std::uint64_t &memoryLeft);
    __declspec(noinline) Edge filter(Edge clicks, const vector<Node> &threeBV, Edge bv, int balance, Weights weights, Build &build, std::uint64_t &memoryLeft);

};

struct ThrPJointFilter::ThreeBV {
    struct Result {
        vector<DecisionDiagram::Node> nodes;
        DecisionDiagram::Edge root; // 引用 nodes 的节点编号，重建决策图后失效。
    };

    bool measure(const ThrPGeometry<2> &geometry, const MineGraph::Result &mines, Result &result,
                 std::uint64_t &memoryLeft, std::uint64_t &visited, ThrPObserver<std::uint64_t> progress);

  private:
    struct Workspace;
    Workspace &getWorkspace();
};

struct ThrPJointFilter::Clicks {
    struct Step {
        int scanIndex, variable; // variable 为 -1 时，本步只结算当前格。
        bool resolvesCell;
    };
    struct Layout {
        // 只记录当前窗口内的雷位，以及后续合法雷位和 3BV 的决策图节点。
        unsigned pattern;
        std::uint32_t legal, bv;
        bool operator==(const Layout &) const = default;
    };
    struct LayoutHash {
        std::size_t operator()(const Layout &layout) const {
            // 哈希输入在局部雷位和合法后缀编号之间留一位。
            constexpr int legalShift = MineGraph::windowBits + 1;
            return splitmix64(((std::uint64_t)layout.legal << legalShift | layout.pattern) ^ (layout.bv * 0x9e3779b97f4a7c15ULL));
        }
    };
    template <typename Word> struct Visit {
        // 低位是几何状态编号，高位是加上偏移的有符号预算差。
        // 预算差在 ±71 个 3BV 内，每个 3BV 占 1 个预算单位时用 8 位，其余用 16 位。
        static constexpr int balanceBits = sizeof(Word) == sizeof(std::uint32_t) ? 8 : 16;
        static constexpr int balanceBias = 1 << (balanceBits - 1);
        Word word;

        Visit(std::uint32_t geometry, int balance) : word(geometry | ((Word)(balance + balanceBias) << FrontierStep::stateIdBits)) {}
        std::uint32_t geometry() const { return word & FrontierStep::stateIdMask; }
        int balance() const { return (int)(word >> FrontierStep::stateIdBits) - balanceBias; }
    };
    struct Move {
        std::size_t destination; // 下一层分组索引加 1，0 表示没有可行后缀。
        std::uint16_t budgetGain, maxFutureBudget;
        FrontierStep::Cell withoutChord, withChord; // withChord 为 Passive 时没有双击分支。
        std::uint8_t unflagCost;
    };
    struct Group {
        std::size_t begin, end; // 本组在 ForwardLevel::visits 中的范围。
        std::uint32_t bv;
        Move moves[2];
    };
    template <typename Word> struct ForwardLevel {
        vector<Group> groups;
        vector<Visit<Word>> visits;
    };
    struct Source {
        std::size_t previous[2]; // 指向同一后继分组的上一条分支，编码为 2 * 前驱分组编号 + 雷位分支 + 1。
        bool countedForProgress;
    };
    template <typename Word> struct Answer {
        Visit<Word> visit;
        DecisionDiagram::Edge clicks;
    };
    struct Range {
        std::size_t begin, end;
        std::uint32_t bv;
    };
    template <typename Word> struct AnswerLevel {
        vector<Range> ranges; // 与同一层的正推分组编号一一对应，范围指向本层的 answers。
        vector<Answer<Word>> answers;
    };
    template <typename Word> struct History {
        std::vector<ForwardLevel<Word>> forward;
        vector<Visit<Word>> pending;
        AnswerLevel<Word> backward[2];

        void release() {
            forward.clear();
            pending.release();
            for (AnswerLevel<Word> &level : backward) {
                level.ranges.release();
                level.answers.release();
            }
        }
    };

    bool select(const ThrPGeometry<2> &geometry, const MineGraph::Result &mines, const ThreeBV::Result &threeBV, const ThrPView<2> &view, int spent, Weights weights,
                std::uint64_t &memoryLeft, vector<ThrPLayout<2>> &matches, std::uint64_t &visited, ThrPObserver<std::uint64_t> progress);

  private:
    struct Workspace;
    Workspace &getWorkspace();

    template <typename Word>
    bool select(const ThrPGeometry<2> &geometry, const MineGraph::Result &mines, const ThreeBV::Result &threeBV, const ThrPView<2> &view, int spent, Weights weights,
                std::uint64_t &memoryLeft, vector<ThrPLayout<2>> &matches, std::uint64_t &visited, ThrPObserver<std::uint64_t> progress);
    template <typename Word>
    bool forward(const MineGraph::Result &mines, const ThreeBV::Result &threeBV, const ThrPView<2> &view, int spent, Weights weights,
                 const vector<Step> &steps, const int *hiddenNeighbors, std::vector<ForwardLevel<Word>> &levels, vector<Visit<Word>> &pending,
                 FrontierStep::Layer *layers, FrontierStep::Pool &frontiers, std::uint64_t &memoryLeft, std::uint64_t &visited, ThrPObserver<std::uint64_t> progress);
    template <typename Word>
    bool backward(const vector<Step> &steps, std::vector<ForwardLevel<Word>> &levels, AnswerLevel<Word> (&answers)[2], const vector<DecisionDiagram::Node> &bvNodes,
                  FrontierStep::Layer *layers, FrontierStep::Pool &frontiers, DecisionDiagram::Build &output, Weights weights,
                  DecisionDiagram::Edge &root, std::uint64_t &memoryLeft, std::uint64_t visited, ThrPObserver<std::uint64_t> progress);
    bool prepareMoves(const MineGraph::Result &mines, const vector<DecisionDiagram::Node> &bvNodes, const ThrPView<2> &view,
                      const Step &step, int end, int hiddenNeighbors, int bvWeight, const vector<Layout> &before, vector<Group> &groups,
                      vector<Layout> &after, vector<std::size_t> &sources, vector<Source> &origins, std::uint64_t &memoryLeft);
    template <bool resolvesCell>
    int choices(const Move &move, std::uint32_t state, int balance, int clickWeight, FrontierStep::Layer &layer, FrontierStep::Pool &frontiers,
                FrontierStep::Transition (&result)[2], std::uint64_t &memoryLeft);
    template <bool resolvesCell, typename Word>
    bool advance(const ForwardLevel<Word> &from, ForwardLevel<Word> &to, const vector<Layout> &layouts, const vector<std::size_t> &sources,
                 vector<Source> &origins, vector<std::size_t> &index, FrontierStep::Layer &layer, FrontierStep::Pool &frontiers,
                 vector<Visit<Word>> &pending, int clickWeight, std::uint64_t &memoryLeft, std::uint64_t &visited, ThrPObserver<std::uint64_t> progress);
    template <bool resolvesCell, typename Word>
    bool buildAnswers(const Step &step, const ForwardLevel<Word> &from, const AnswerLevel<Word> &tails, AnswerLevel<Word> &heads,
                      const vector<DecisionDiagram::Node> &bvNodes, vector<std::size_t> (&index)[2], FrontierStep::Layer &layer,
                      FrontierStep::Pool &frontiers, DecisionDiagram::Build &output, Weights weights, std::uint64_t &memoryLeft,
                      std::uint64_t visited, ThrPObserver<std::uint64_t> progress);
    void collect(const MineGraph::Result &mines, const vector<DecisionDiagram::Node> &bvNodes,
                 const vector<DecisionDiagram::Node> &clickNodes, int variable, std::uint32_t legal,
                 DecisionDiagram::Edge bv, DecisionDiagram::Edge clicks, ThrPCells<2> layout, vector<ThrPLayout<2>> &matches);
};

struct ThrPJointFilter::MineGraph::Workspace {
    using Memo = FlatHashTable<std::uint64_t, std::uint32_t>;
    struct ScanCell {
        std::uint8_t cell, first, last;
    };
    struct Equations {
        ThrPCells<2> active, used;
    };
    struct Level {
        // 切自 equationIds，重新选择扫描方向或约束化简后失效。
        vectorPool<std::uint8_t>::vector active, used;
    };

    std::vector<Memo> memo;
    vector<ScanCell> scans;
    vector<Equations> equations;
    vector<Level> levels;
    vectorPool<std::uint8_t> equationIds;
};

struct ThrPJointFilter::ThreeBV::Workspace {
    using Memo = FlatHashTable<std::uint64_t, DecisionDiagram::Edge>;

    std::vector<Memo> memo;
    std::vector<FrontierStep::Layer> layers;
    FrontierStep::Pool frontiers;
    DecisionDiagram::Tables tables;

    std::uint64_t release();
};

struct ThrPJointFilter::Clicks::Workspace {
    History<std::uint32_t> compact;
    History<std::uint64_t> wide;
    vector<Step> steps;
    vector<Layout> layouts[2];
    FlatHashTable<Layout, std::size_t, LayoutHash> layoutIndex;
    vector<std::size_t> sources, index[2];
    vector<Source> origins;
    vector<DecisionDiagram::Node> clickNodes;
    DecisionDiagram::Tables tables;
    std::vector<FrontierStep::Layer> layers;
    FrontierStep::Pool frontiers;

    template <typename Word> History<Word> &history() {
        if constexpr (sizeof(Word) == sizeof(std::uint32_t)) return compact;
        else return wide;
    }

    std::uint64_t releaseForwardScratch();
    void release();
};

struct ThrPJointFilter::Workspace {
    MineGraph::Result graph;
    ThreeBV::Result threeBV;

    void release() {
        graph.release();
        threeBV.nodes.release();
    }
};

__declspec(noinline) ThrPJointFilter::MineGraph::Workspace &ThrPJointFilter::MineGraph::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

__declspec(noinline) ThrPJointFilter::ThreeBV::Workspace &ThrPJointFilter::ThreeBV::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

__declspec(noinline) ThrPJointFilter::Clicks::Workspace &ThrPJointFilter::Clicks::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

void ThrPJointFilter::MineGraph::Result::release() {
    nodes.release();
    steps.release();
    variables.release();
    groups.data.release();
}

__declspec(noinline) ThrPJointFilter::Workspace &ThrPJointFilter::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

std::size_t ThrPJointFilter::select(const ThrPGeometry<2> &geometry, const ThrPConstraints<2>::Result &constraints, const ThrPView<2> &view, int spent, int minThrPPercent,
                                    std::uint64_t memoryBytes, vector<ThrPLayout<2>> &matches, std::uint64_t &visited, ThrPObserver<std::uint64_t> progress) {
    if (!memoryBytes) return 0;
    Workspace &workspace = getWorkspace();
    std::uint64_t memoryLeft = std::min<std::uint64_t>(memoryBytes, std::numeric_limits<std::size_t>::max());
    MineGraph::Result &graph = workspace.graph;
    ThreeBV::Result &threeBV = workspace.threeBV;
    const int percent = std::min(minThrPPercent, 100 * (geometry.board.cells - geometry.board.mines) + 1);
    const int divisor = std::gcd(percent, 100);
    const Weights weights{100 / divisor, percent / divisor};
    std::size_t legal = 0;
    {
        // 输出排序另用存储，先释放联合筛选的决策图。
        struct Cleanup {
            Workspace &workspace;
            ~Cleanup() { workspace.release(); }
        } cleanup{workspace};
        if (!MineGraph().build(geometry, constraints, graph, memoryLeft, visited, progress)) return 0;
        progress(visited);
        if (!ThreeBV().measure(geometry, graph, threeBV, memoryLeft, visited, progress)) return 0;
        progress(visited);
        if (Clicks().select(geometry, graph, threeBV, view, spent, weights, memoryLeft, matches, visited, progress))
            legal = graph.nodes[graph.root].count;
    }
    if (legal) ThrPConstraints<2>().sort(constraints, matches);
    return legal;
}

bool ThrPJointFilter::MineGraph::build(const ThrPGeometry<2> &geometry, const ThrPConstraints<2>::Result &constraints, Result &result, std::uint64_t &memoryLeft, std::uint64_t &visited, ThrPObserver<std::uint64_t> progress) {
    Workspace &workspace = getWorkspace();
    std::vector<Workspace::Memo> &memo = workspace.memo;
    struct Cleanup {
        std::vector<Workspace::Memo> &memo;
        std::uint64_t &memoryLeft;
        ~Cleanup() {
            for (const Workspace::Memo &table : memo) memoryLeft += table.allocatedBytes();
            memo.clear();
        }
    } cleanup{memo, memoryLeft};
    memo.resize(constraints.cells.size);
    return buildGraph(geometry, constraints, result, memoryLeft, visited, progress);
}

bool ThrPJointFilter::MineGraph::buildGraph(const ThrPGeometry<2> &geometry, const ThrPConstraints<2>::Result &constraints, Result &result, std::uint64_t &memoryLeft, std::uint64_t &visited, ThrPObserver<std::uint64_t> progress) {
    constexpr int radius = windowRadius;
    const ThrPCells<2> *adjacent = geometry.adjacent;
    Workspace &workspace = getWorkspace();
    std::vector<Workspace::Memo> &memo = workspace.memo;
    vector<Workspace::ScanCell> &scans = workspace.scans;
    vector<Workspace::Equations> &equations = workspace.equations;
    vector<Workspace::Level> &levels = workspace.levels;
    vectorPool<std::uint8_t> &equationIds = workspace.equationIds;
    result.fixedMines = constraints.fixedMines;
    result.steps.resize(cells);
    result.variables.resize(constraints.cells.size);
    equations.resize(constraints.cells.size);
    levels.resize(constraints.cells.size);

    constexpr int directions = 8; // 四种行列翻转，各扫描横向和纵向。
    struct Order {
        int direction, maxLiveVariables, liveVariableSquares;
    } orders[directions];
    scans.resize(directions * cells);
    for (int direction = 0; direction < directions; ++direction) {
        Order &order = orders[direction];
        Workspace::ScanCell *scan = scans.data + direction * cells;
        int rank[cells], active[cells]{};
        for (int i = 0; i < cells; ++i) {
            int row = i / side, col = i % side;
            if (direction & 4) std::swap(row, col);
            if (direction & 1) row = side - 1 - row;
            if (direction & 2) col = side - 1 - col;
            scan[i].cell = row * side + col;
            rank[scan[i].cell] = i;
        }
        for (int position = 0; position < cells; ++position) {
            const int cell = scan[position].cell;
            int first = position, last = position;
            adjacent[cell].forEachSetBit([&](int other) {
                if (constraints.digits[other] < unrevealedDigit || constraints.fixedMines.test(other)) return;
                first = std::min(first, rank[other]);
                last = std::max(last, rank[other]);
            });
            scan[position].first = first;
            scan[position].last = last;
            if (constraints.unknown.test(cell))
                for (int step = first; step <= last; ++step) ++active[step];
        }
        order = {direction, 0, 0};
        for (int n : active) {
            order.maxLiveVariables = std::max(order.maxLiveVariables, n);
            order.liveVariableSquares += n * n;
        }
    }

    std::sort(orders, orders + directions, [](Order a, Order b) {
        if (a.maxLiveVariables != b.maxLiveVariables) return a.maxLiveVariables < b.maxLiveVariables;
        if (a.liveVariableSquares != b.liveVariableSquares) return a.liveVariableSquares < b.liveVariableSquares;
        return a.direction < b.direction;
    });

    for (const Order &order : orders) {
        const Workspace::ScanCell *scan = scans.data + order.direction * cells;
        int rank[cells], unknown[cells], n = 0;
        for (int at = 0; at < cells; ++at) {
            rank[scan[at].cell] = at;
            if (constraints.unknown.test(scan[at].cell)) unknown[n++] = at;
        }
        std::sort(unknown, unknown + n, [&](int a, int b) {
            return scan[a].first != scan[b].first ? scan[a].first < scan[b].first : a < b;
        });
        result.groups.data.size = 0;
        for (int i = 0, v = 0; i < cells; ++i) {
            Step &step = result.steps[i];
            step = {};
            step.cell = scan[i].cell;
            step.digit = constraints.digits[step.cell];
            adjacent[step.cell].forEachSetBit([&](int other) {
                const int distance = rank[other] - i;
                step.neighbors |= 1U << (radius + distance);
            });
            for (int j = std::max(0, i - radius); j <= std::min(cells - 1, i + radius); ++j) {
                const int bit = radius + j - i;
                if (result.fixedMines.test(scan[j].cell)) step.fixedMines |= 1U << bit;
                if (scan[j].last >= i && constraints.unknown.test(scan[j].cell)) step.live |= 1U << bit;
            }
            std::uint16_t uses[radius]{};
            for (int j = std::max(0, i - radius); j < i; ++j) {
                const int bit = radius + j - i;
                if (!(step.live & (1U << bit))) continue;
                adjacent[scan[j].cell].forEachSetBit([&](int other) {
                    const int pos = rank[other];
                    if (pos >= i && constraints.digits[other] == unrevealedDigit && !constraints.fixedMines.test(other)) uses[bit] |= 1U << (pos - i);
                });
            }
            step.groups = result.groups.push_back();
            for (int bit = 0; bit < radius; ++bit) {
                if (!uses[bit]) continue;
                unsigned group = 1U << bit;
                for (int other = bit + 1; other < radius; ++other) {
                    if (uses[other] != uses[bit]) continue;
                    group |= 1U << other;
                    uses[other] = 0;
                }
                if ((group & (group - 1)) != 0) result.groups.push_back(step.groups, group);
            }
            for (; v < n && scan[unknown[v]].first == i; ++v) {
                result.variables[v] = {scan[unknown[v]].cell, (std::uint8_t)(radius + unknown[v] - i)};
            }
            step.variableEnd = v;
        }

        int demand[cells], remaining[cells]{};
        std::uint8_t feasible[cells]{};
        for (int i = 0; i < n; ++i) {
            memo[i].clear();
            equations[i] = {};
        }
        for (int e = 0; e < (int)constraints.equations.size; ++e) {
            const ThrPConstraints<2>::Equation &equation = constraints.equations[e];
            demand[e] = equation.demand;
            int first = n, last = 0;
            for (int i = 0; i < n; ++i) {
                if (!equation.unknown.test(result.variables[i].cell)) continue;
                first = std::min(first, i);
                last = i;
                ++remaining[e];
                equations[i].used.set(e);
            }
            for (int i = first + 1; i <= last; ++i) equations[i].active.set(e);
        }

        constexpr int demandBits = 4;
        // 键给剩余总雷数留 8 位，每个仍需检查的约束用 4 位记录剩余雷数。
        constexpr int totalMinesBits = 8;
        constexpr int maxActive = (std::numeric_limits<std::uint64_t>::digits - totalMinesBits) / demandBits;
        equationIds.data.resize(0);
        bool wide = false;
        for (int i = 0; i < n; ++i) {
            if (equations[i].active.popcount() > maxActive) { wide = true; break; }
            Workspace::Level &level = levels[i];
            level.active = equationIds.push_back();
            equations[i].active.forEachSetBit([&](int e) { equationIds.push_back(level.active, e); });
            level.used = equationIds.push_back();
            equations[i].used.forEachSetBit([&](int e) { equationIds.push_back(level.used, e); });
        }
        if (wide) continue;

        vector<Node> &nodes = result.nodes;
        if (!nodes.resize(2, memoryLeft)) return false;
        nodes[0] = {{0, 0}, 0};
        nodes[1] = {{0, 0}, 1};
        std::uint64_t saved = 0;
        bool full = false;
        auto add = [&](auto &self, int depth, int minesLeft) -> std::uint32_t {
            if (full) return 0;
            if (depth == n) return 1;
            const Workspace::Level &level = levels[depth];
            // 缓存按决策深度分表，因此键只记录剩余总雷数和仍有待定格的约束余额。
            std::uint64_t key = minesLeft;
            for (int e : equationIds.span(level.active)) key = (key << demandBits) | demand[e];
            if (const std::uint32_t *found = memo[depth].find(key)) return *found;

            const int left = n - depth - 1;
            bool canBeSafe = minesLeft <= left, canBeMine = minesLeft > 0;
            for (int e : equationIds.span(level.used)) {
                canBeSafe &= --remaining[e] >= demand[e];
                canBeMine &= demand[e] > 0;
            }
            const std::uint32_t safe = canBeSafe ? self(self, depth + 1, minesLeft) : 0;
            std::uint32_t mine = 0;
            if (canBeMine) {
                for (int e : equationIds.span(level.used)) --demand[e];
                mine = self(self, depth + 1, minesLeft - 1);
                for (int e : equationIds.span(level.used)) ++demand[e];
            }
            for (int e : equationIds.span(level.used)) ++remaining[e];
            if (full) return 0;
            std::uint32_t id = 0;
            if (safe || mine) {
                id = nodes.size;
                if (id > maxNode || !nodes.push_back({{safe, mine}, nodes[safe].count + nodes[mine].count}, memoryLeft)) {
                    full = true;
                    return 0;
                }
                feasible[depth] |= (safe ? 1 : 0) | (mine ? 2 : 0);
            }
            if (!(++saved & 32767)) progress(visited + saved);
            if (!memo[depth].emplace(key, id, memoryLeft)) full = true;
            return id;
        };
        result.root = add(add, 0, constraints.remainingMines);
        visited += saved;
        if (full || !result.root) continue;

        ThrPCells<2> fixed, newMines;
        for (int i = 0; i < n; ++i) {
            if (feasible[i] == 3) continue;
            const int cell = result.variables[i].cell;
            fixed.set(cell);
            if (feasible[i] == 2) newMines.set(cell);
        }
        if (!fixed.any()) return true;

        // 全体合法雷图都同值的格，只参与后续几何计算。
        const ThrPConstraints<2>::Result reduced = ThrPConstraints<2>().reduce(constraints, fixed, newMines);
        return buildGraph(geometry, reduced, result, memoryLeft, visited, progress);
    }
    return false;
}

bool ThrPJointFilter::ThreeBV::measure(const ThrPGeometry<2> &geometry, const MineGraph::Result &mines, Result &result,
                                    std::uint64_t &memoryLeft, std::uint64_t &visited, ThrPObserver<std::uint64_t> progress) {
    constexpr unsigned current = MineGraph::currentCellBit;
    using Edge = DecisionDiagram::Edge;
    using Cell = FrontierStep::Cell;
    Workspace &workspace = getWorkspace();
    std::vector<Workspace::Memo> &memo = workspace.memo;
    std::vector<FrontierStep::Layer> &layers = workspace.layers;
    FrontierStep::Pool &frontiers = workspace.frontiers;
    DecisionDiagram::Tables &tables = workspace.tables;
    DecisionDiagram::Build diagram{result.nodes, tables};
    struct Cleanup {
        Workspace &workspace;
        std::uint64_t &memoryLeft;
        ~Cleanup() { memoryLeft += workspace.release(); }
    } cleanup{workspace, memoryLeft};
    memo.resize(cells + mines.variables.size);
    layers.resize(cells);
    if (!frontiers.clear(memoryLeft)) return false;
    ThrPCells<2> shown, shownZeros, alreadyCovered, relevant, active;
    int scan[cells];
    const ThrPCells<2> *adjacent = geometry.adjacent;
    for (int i = 0; i < cells; ++i) {
        const MineGraph::Step &step = mines.steps[i];
        scan[i] = step.cell;
        if (step.digit < MineGraph::unrevealedDigit) shown.set(step.cell);
        if (!step.digit) {
            shownZeros.set(step.cell);
            alreadyCovered |= adjacent[step.cell];
        }
    }
    const bool partial = (alreadyCovered & ~shown).any();
    int knownBv = 0;
    if (!partial) {
        ThrPCells<2> pending = shownZeros;
        while (pending.any()) {
            ++knownBv;
            ThrPCells<2> busy;
            busy.set(pending.firstSetBit());
            do {
                pending &= ~busy;
                ThrPCells<2> touching;
                busy.forEachSetBit([&](int cell) { touching |= adjacent[cell]; });
                busy = pending & touching;
            } while (busy.any());
        }
    }
    for (int i = 0; i < cells; ++i) {
        const MineGraph::Step &step = mines.steps[i];
        if ((step.fixedMines & current) || (!partial && !step.digit)) continue;
        if (step.digit > 0 && step.digit < MineGraph::unrevealedDigit) {
            if (alreadyCovered.test(step.cell)) continue;
            if ((adjacent[step.cell] & ~shown).popcount() == step.digit) {
                ++knownBv;
                continue;
            }
        }
        relevant.set(step.cell);
        if (!step.digit || (step.digit == MineGraph::unrevealedDigit && !(step.fixedMines & step.neighbors))) active.set(step.cell);
    }
    FrontierStep frontierStep;
    if (!frontierStep.project(geometry, scan, relevant, active, {}, layers.data())) return false;
    if (!diagram.clear(memoryLeft)) return false;
    DecisionDiagram values;
    bool failed = false;
    std::uint64_t states = 0;
    auto measure = [&](auto &self, int at, int variable, unsigned pattern, std::uint32_t legal, std::uint32_t frontier) -> Edge {
        if (!legal || failed || diagram.full) return {0, 0};
        if (at == cells) return {1, 0};
        const MineGraph::Step &step = mines.steps[at];
        const unsigned carry = variable == step.variableEnd && at + 1 < cells ? MineGraph().project(mines, at + 1, pattern) : 0;
        if (variable == step.variableEnd && !relevant.test(step.cell)) return self(self, at + 1, variable, carry, legal, frontier);
        constexpr int frontierOffset = MineGraph::windowBits + MineGraph::nodeIdBits;
        static_assert(frontierOffset + FrontierStep::stateIdBits <= std::numeric_limits<std::uint64_t>::digits);
        const std::uint64_t key = ((std::uint64_t)frontier << frontierOffset) | ((std::uint64_t)legal << MineGraph::windowBits) | pattern;
        FlatHashTable<std::uint64_t, Edge> &layer = memo[at + variable];
        if (const Edge *cached = layer.find(key)) return *cached;
        if (!(++states & 32767)) progress(visited + states);

        Edge result;
        if (variable < step.variableEnd) {
            const MineGraph::Node &node = mines.nodes[legal];
            const Edge safe = self(self, at, variable + 1, pattern, node.next[0], frontier);
            const Edge mine = self(self, at, variable + 1, pattern | (1U << mines.variables[variable].windowBit), node.next[1], frontier);
            if (failed || diagram.full) return {0, 0};
            result = values.choice(variable, safe, mine, diagram, memoryLeft);
        } else {
            const unsigned bits = pattern | step.fixedMines;
            const Cell cell = bits & current ? Cell::Passive
                : step.digit < MineGraph::unrevealedDigit ? (step.digit ? Cell::Number : Cell::Active)
                : bits & step.neighbors ? Cell::Number : Cell::Active;
            const FrontierStep::Transition stepResult = frontierStep.next(frontier, cell, layers[at], frontiers, memoryLeft);
            if (stepResult.cost < 0) {
                failed = true;
                return {0, 0};
            }
            result = self(self, at + 1, variable, carry, legal, stepResult.state);
            if (result.node) result.value += stepResult.cost;
        }
        if (!failed && !diagram.full && !layer.emplace(key, result, memoryLeft)) failed = true;
        return result;
    };

    result.root = measure(measure, 0, 0, 0, mines.root, 0);
    visited += states;
    if (failed || diagram.full) return false;
    result.root.value += knownBv;
    return true;
}

std::uint64_t ThrPJointFilter::ThreeBV::Workspace::release() {
    std::uint64_t bytes = frontiers.states.release() + frontiers.index.allocatedBytes() + tables.release();
    frontiers.index = {};
    for (const Memo &table : memo) bytes += table.allocatedBytes();
    for (const FrontierStep::Layer &layer : layers) bytes += layer.transitions.allocatedBytes();
    memo.clear();
    layers.clear();
    return bytes;
}

bool ThrPJointFilter::Clicks::select(const ThrPGeometry<2> &geometry, const MineGraph::Result &mines, const ThreeBV::Result &threeBV, const ThrPView<2> &view, int spent, Weights weights,
                                    std::uint64_t &memoryLeft, vector<ThrPLayout<2>> &matches, std::uint64_t &visited, ThrPObserver<std::uint64_t> progress) {
    if (weights.bv == 1) return select<std::uint32_t>(geometry, mines, threeBV, view, spent, weights, memoryLeft, matches, visited, progress);
    return select<std::uint64_t>(geometry, mines, threeBV, view, spent, weights, memoryLeft, matches, visited, progress);
}

std::uint64_t ThrPJointFilter::Clicks::Workspace::releaseForwardScratch() {
    const std::uint64_t bytes = layouts[0].release() + layouts[1].release() + sources.release() + origins.release() + layoutIndex.allocatedBytes();
    layoutIndex = {};
    return bytes;
}

void ThrPJointFilter::Clicks::Workspace::release() {
    releaseForwardScratch();
    compact.release();
    wide.release();
    for (vector<std::size_t> &slots : index) slots.release();
    layers.clear();
    frontiers.states.release();
    frontiers.index = {};
    clickNodes.release();
    tables.release();
}

template <typename Word>
bool ThrPJointFilter::Clicks::select(const ThrPGeometry<2> &geometry, const MineGraph::Result &mines, const ThreeBV::Result &threeBV, const ThrPView<2> &view, int spent, Weights weights,
                                    std::uint64_t &memoryLeft, vector<ThrPLayout<2>> &matches, std::uint64_t &visited, ThrPObserver<std::uint64_t> progress) {
    Workspace &workspace = getWorkspace();
    struct Cleanup {
        Workspace &workspace;
        ~Cleanup() { workspace.release(); }
    } cleanup{workspace};

    History<Word> &history = workspace.history<Word>();
    std::vector<ForwardLevel<Word>> &levels = history.forward;
    vector<Visit<Word>> &pending = history.pending;
    AnswerLevel<Word> (&answers)[2] = history.backward;
    vector<Step> &steps = workspace.steps;
    vector<DecisionDiagram::Node> &clickNodes = workspace.clickNodes;
    DecisionDiagram::Tables &tables = workspace.tables;
    DecisionDiagram::Build output{clickNodes, tables};
    std::vector<FrontierStep::Layer> &layers = workspace.layers;
    FrontierStep::Pool &frontiers = workspace.frontiers;
    if (!frontiers.clear(memoryLeft) || !output.clear(memoryLeft)) return false;
    if (weights.bv * (threeBV.root.value + threeBV.nodes[threeBV.root.node].maximum) < weights.click * spent) return true;
    layers.resize(cells);

    int scan[cells], hiddenNeighbors[cells];
    ThrPCells<2> active, relevant;
    for (int i = 0; i < cells; ++i) {
        const MineGraph::Step &step = mines.steps[i];
        scan[i] = step.cell;
        hiddenNeighbors[i] = (geometry.adjacent[step.cell] & ~view.revealed).popcount();
        const bool revealed = step.digit < MineGraph::unrevealedDigit;
        const int fixedNear = std::popcount(step.fixedMines & step.neighbors);
        const bool mayActivate = revealed ? step.digit && hiddenNeighbors[i] - step.digit >= 2
            : !(step.fixedMines & MineGraph::currentCellBit) && (!fixedNear || hiddenNeighbors[i] - fixedNear >= 2);
        if (mayActivate) active.set(step.cell);
        if (revealed ? mayActivate : !(view.flags.test(step.cell) && (step.fixedMines & MineGraph::currentCellBit))) relevant.set(step.cell);
    }
    FrontierStep frontierStep;
    if (!frontierStep.project(geometry, scan, relevant, active, view.revealed, layers.data())) return false;

    // 若最后一颗雷位确定后即可判断当前格，同一步结算两类转移。
    steps.resize(cells + mines.variables.size + 1);
    int count = 0;
    for (int i = 0, variable = 0; i < cells; ++i) {
        const bool resolves = relevant.test(scan[i]);
        const int variableEnd = mines.steps[i].variableEnd;
        const bool hasNewVariable = variable < variableEnd;
        for (; variable < variableEnd; ++variable)
            steps[count++] = {i, variable, resolves && variable + 1 == variableEnd};
        if (resolves && !hasNewVariable) steps[count++] = {i, -1, true};
    }
    // 最后一项仅提供扫描终点，正推和倒推都不执行它。
    steps[count] = {cells, -1, false};
    steps.resize(count + 1);
    levels.resize(steps.size);
    if (!forward(mines, threeBV, view, spent, weights, steps, hiddenNeighbors, levels, pending, layers.data(), frontiers, memoryLeft, visited, progress)) return false;
    if (!levels.back().visits.size) return true;
    memoryLeft += pending.release() + workspace.releaseForwardScratch();

    DecisionDiagram::Edge root{0, 0};
    if (!backward(steps, levels, answers, threeBV.nodes, layers.data(), frontiers, output, weights, root, memoryLeft, visited, progress)) return false;
    collect(mines, threeBV.nodes, clickNodes, 0, mines.root, threeBV.root, root, mines.fixedMines, matches);
    return true;
}

template <typename Word>
bool ThrPJointFilter::Clicks::forward(const MineGraph::Result &mines, const ThreeBV::Result &threeBV, const ThrPView<2> &view, int spent, Weights weights,
                                     const vector<Step> &steps, const int *hiddenNeighbors, std::vector<ForwardLevel<Word>> &levels, vector<Visit<Word>> &pending,
                                     FrontierStep::Layer *layers, FrontierStep::Pool &frontiers, std::uint64_t &memoryLeft, std::uint64_t &visited,
                                     ThrPObserver<std::uint64_t> progress) {
    Workspace &workspace = getWorkspace();
    vector<Layout> (&layouts)[2] = workspace.layouts;
    vector<std::size_t> &index = workspace.index[0];
    vector<std::size_t> &sources = workspace.sources;
    vector<Source> &origins = workspace.origins;
    if (!layouts[0].push_back({0, mines.root, threeBV.root.node}, memoryLeft)
        || !levels[0].groups.push_back({0, 1, threeBV.root.node, {}}, memoryLeft)
        || !levels[0].visits.push_back({0, weights.bv * threeBV.root.value - weights.click * spent}, memoryLeft)) return false;
    for (int i = 0; i + 1 < (int)steps.size; ++i) {
        const Step step = steps[i];
        ForwardLevel<Word> &from = levels[i], &to = levels[i + 1];
        vector<Layout> &after = layouts[(i + 1) & 1];
        const int end = std::min(steps[i + 1].scanIndex, cells - 1);
        if (!prepareMoves(mines, threeBV.nodes, view, step, end, hiddenNeighbors[step.scanIndex], weights.bv, layouts[i & 1], from.groups,
                          after, sources, origins, memoryLeft)) return false;
        FrontierStep::Layer &layer = layers[step.scanIndex];
        const bool advanced = step.resolvesCell
            ? advance<true>(from, to, after, sources, origins, index, layer, frontiers, pending, weights.click, memoryLeft, visited, progress)
            : advance<false>(from, to, after, sources, origins, index, layer, frontiers, pending, weights.click, memoryLeft, visited, progress);
        if (!advanced) return false;
        // 倒推只为仍能达标的雷位重新生成点击转移。
        if (step.resolvesCell) memoryLeft += layer.transitions.release();
        progress(visited);
        if (!to.visits.size) break;
    }
    return true;
}

template <typename Word>
bool ThrPJointFilter::Clicks::backward(const vector<Step> &steps, std::vector<ForwardLevel<Word>> &levels, AnswerLevel<Word> (&answers)[2],
                                      const vector<DecisionDiagram::Node> &bvNodes, FrontierStep::Layer *layers, FrontierStep::Pool &frontiers,
                                      DecisionDiagram::Build &output, Weights weights, DecisionDiagram::Edge &root, std::uint64_t &memoryLeft,
                                      std::uint64_t visited, ThrPObserver<std::uint64_t> progress) {
    Workspace &workspace = getWorkspace();
    vector<std::size_t> (&index)[2] = workspace.index;
    const int count = (int)steps.size - 1;
    ForwardLevel<Word> &last = levels[count];
    AnswerLevel<Word> &terminal = answers[count & 1];
    if (!terminal.answers.resize(last.visits.size, memoryLeft) || !terminal.ranges.resize(last.groups.size, memoryLeft)) return false;
    for (std::size_t i = 0; i < last.visits.size; ++i) terminal.answers[i] = {last.visits[i], {1, 0}};
    for (std::size_t i = 0; i < last.groups.size; ++i) {
        const Group &group = last.groups[i];
        terminal.ranges[i] = {group.begin, group.end, group.bv};
    }
    memoryLeft += last.visits.release() + last.groups.release();
    for (int i = count - 1; i >= 0; --i) {
        const Step step = steps[i];
        ForwardLevel<Word> &from = levels[i];
        const AnswerLevel<Word> &tails = answers[(i + 1) & 1];
        AnswerLevel<Word> &heads = answers[i & 1];
        FrontierStep::Layer &layer = layers[step.scanIndex];
        const bool built = step.resolvesCell
            ? buildAnswers<true>(step, from, tails, heads, bvNodes, index, layer, frontiers, output, weights, memoryLeft, visited, progress)
            : buildAnswers<false>(step, from, tails, heads, bvNodes, index, layer, frontiers, output, weights, memoryLeft, visited, progress);
        if (!built) return false;
        memoryLeft += from.visits.release() + from.groups.release();
        if (step.resolvesCell) memoryLeft += layer.transitions.release();
        progress(visited);
        if (!heads.answers.size) return true;
    }
    root = answers[0].answers[0].clicks;
    return true;
}

bool ThrPJointFilter::Clicks::prepareMoves(const MineGraph::Result &mines, const vector<DecisionDiagram::Node> &bvNodes, const ThrPView<2> &view,
                                         const Step &step, int end, int hiddenNeighbors, int bvWeight, const vector<Layout> &before, vector<Group> &groups,
                                         vector<Layout> &after, vector<std::size_t> &sources, vector<Source> &origins, std::uint64_t &memoryLeft) {
    const MineGraph::Step &placement = mines.steps[step.scanIndex];
    const bool shown = placement.digit < MineGraph::unrevealedDigit, flagged = view.flags.test(placement.cell);
    Workspace &workspace = getWorkspace();
    FlatHashTable<Layout, std::size_t, LayoutHash> &layoutIndex = workspace.layoutIndex;
    after.size = sources.size = 0;
    layoutIndex.clear();
    if (!origins.resize(before.size, memoryLeft)) return false;
    DecisionDiagram values;
    for (std::size_t id = 0; id < before.size; ++id) {
        Group &group = groups[id];
        if (group.begin == group.end) continue;
        origins[id].countedForProgress = false;
        const Layout &layout = before[id];
        const int branches = step.variable >= 0 ? 2 : 1;
        for (int bit = 0; bit < branches; ++bit) {
            Move &move = group.moves[bit];
            move = {};
            Layout next = layout;
            if (step.variable >= 0) {
                next.legal = mines.nodes[layout.legal].next[bit];
                if (!next.legal) continue;
                const DecisionDiagram::Edge bv = values.branch(bvNodes, {layout.bv, 0}, step.variable, bit);
                next.bv = bv.node;
                if (!next.bv) continue;
                move.budgetGain = bvWeight * bv.value;
                next.pattern |= (unsigned)bit << mines.variables[step.variable].windowBit;
            }
            move.maxFutureBudget = bvWeight * bvNodes[next.bv].maximum;
            if (step.resolvesCell) {
                const unsigned bits = next.pattern | placement.fixedMines;
                const int digit = shown ? placement.digit : std::popcount(bits & placement.neighbors);
                const bool mine = bits & MineGraph::currentCellBit;
                move.unflagCost = flagged && !mine;
                if (!mine && digit && hiddenNeighbors - digit >= 2)
                    move.withChord = shown ? FrontierStep::Cell::RevealedCenter : FrontierStep::Cell::Active;
                move.withoutChord = mine ? (flagged ? FrontierStep::Cell::Passive : FrontierStep::Cell::Mine)
                    : shown ? FrontierStep::Cell::Passive : digit ? FrontierStep::Cell::Number : FrontierStep::Cell::Active;
            }
            for (int at = step.scanIndex + 1; at <= end; ++at) next.pattern = MineGraph().project(mines, at, next.pattern);
            std::size_t *destination = layoutIndex.getOrInsert(next, memoryLeft);
            if (!destination) return false;
            if (!*destination) {
                *destination = after.size + 1;
                if (!after.push_back(next, memoryLeft) || !sources.push_back(0, memoryLeft)) return false;
            }
            move.destination = *destination;
            std::size_t &first = sources[*destination - 1];
            origins[id].previous[bit] = first;
            first = 2 * id + bit + 1;
        }
    }
    return true;
}

template <bool resolvesCell>
int ThrPJointFilter::Clicks::choices(const Move &move, std::uint32_t state, int balance, int clickWeight, FrontierStep::Layer &layer, FrontierStep::Pool &frontiers,
                                    FrontierStep::Transition (&result)[2], std::uint64_t &memoryLeft) {
    const int available = balance + move.maxFutureBudget;
    if (available < 0) return 0;
    if constexpr (!resolvesCell) {
        result[0] = {state, 0};
        return 1;
    }
    FrontierStep geometry;
    result[0] = geometry.next(state, move.withoutChord, layer, frontiers, memoryLeft);
    if (result[0].cost < 0) return -1;
    int count = 1;
    if (move.withChord != FrontierStep::Cell::Passive && available >= clickWeight * (1 + move.unflagCost)) {
        FrontierStep::Transition take = geometry.next(state, move.withChord, layer, frontiers, memoryLeft);
        if (take.cost < 0) return -1;
        ++take.cost;
        if (result[0].state == take.state) result[0].cost = std::min(result[0].cost, take.cost);
        else result[count++] = take;
    }
    int kept = 0;
    for (int i = 0; i < count; ++i) {
        const int charge = result[i].cost + move.unflagCost;
        if (clickWeight * charge <= available) result[kept++] = {result[i].state, charge};
    }
    return kept;
}

template <bool resolvesCell, typename Word>
bool ThrPJointFilter::Clicks::advance(const ForwardLevel<Word> &from, ForwardLevel<Word> &to, const vector<Layout> &layouts, const vector<std::size_t> &sources,
                                    vector<Source> &origins, vector<std::size_t> &index, FrontierStep::Layer &layer, FrontierStep::Pool &frontiers,
                                    vector<Visit<Word>> &pending, int clickWeight, std::uint64_t &memoryLeft, std::uint64_t &visited,
                                    ThrPObserver<std::uint64_t> progress) {
    pending.size = 0;
    if (!to.groups.resize(layouts.size, memoryLeft)) return false;
    std::fill_n(index.data, index.size, 0);
    for (std::size_t id = 0; id < layouts.size; ++id) {
        const std::size_t begin = pending.size;
        for (std::size_t link = sources[id]; link; ) {
            const std::size_t source = (link - 1) / 2;
            const int bit = (link - 1) & 1;
            const Group &group = from.groups[source];
            const Move &move = group.moves[bit];
            Source &origin = origins[source];
            link = origin.previous[bit];
            // 同一个前驱可以分向两种雷位；进度只在第一次处理它时计数。
            const bool count = !origin.countedForProgress;
            origin.countedForProgress = true;
            for (std::size_t at = group.begin; at < group.end; ++at) {
                if (!(at & 32767)) progress(visited);
                const Visit<Word> visit = from.visits[at];
                const int balance = visit.balance() + move.budgetGain;
                FrontierStep::Transition next[2];
                const int n = choices<resolvesCell>(move, visit.geometry(), balance, clickWeight, layer, frontiers, next, memoryLeft);
                if (n < 0) return false;
                visited += count;
                for (int i = 0; i < n; ++i) {
                    const std::uint32_t state = next[i].state;
                    if (state >= index.size) {
                        const std::size_t old = index.size;
                        if (!index.resize(frontiers.states.size, memoryLeft)) return false;
                        std::fill(index.data + old, index.data + index.size, 0);
                    }
                    const int remaining = balance - clickWeight * next[i].cost;
                    std::size_t &slot = index[state];
                    // 当前雷位独占 [begin, end)，前一个雷位写下的编号均已过期。
                    if (slot <= begin) {
                        if (!pending.push_back({state, remaining}, memoryLeft)) return false;
                        slot = pending.size;
                    } else if (remaining > pending[slot - 1].balance()) pending[slot - 1] = {state, remaining};
                }
            }
        }
        to.groups[id] = {begin, pending.size, layouts[id].bv, {}};
    }
    // 各层共用扩容缓冲。留给倒推的数组按本层实际到达的状态数分配。
    if (!to.visits.resize(pending.size, memoryLeft)) return false;
    std::copy_n(pending.data, pending.size, to.visits.data);
    return true;
}

template <bool resolvesCell, typename Word>
bool ThrPJointFilter::Clicks::buildAnswers(const Step &step, const ForwardLevel<Word> &from, const AnswerLevel<Word> &tails, AnswerLevel<Word> &heads,
                                         const vector<DecisionDiagram::Node> &bvNodes, vector<std::size_t> (&index)[2], FrontierStep::Layer &layer,
                                         FrontierStep::Pool &frontiers, DecisionDiagram::Build &output, Weights weights, std::uint64_t &memoryLeft,
                                         std::uint64_t visited, ThrPObserver<std::uint64_t> progress) {
    const int clickWeight = weights.click;
    DecisionDiagram values;
    const int branches = step.variable < 0 ? 1 : 2;
    for (int bit = 0; bit < branches; ++bit) {
        if (!index[bit].resize(frontiers.states.size, memoryLeft)) return false;
        std::fill_n(index[bit].data, index[bit].size, 0);
    }
    heads.answers.size = 0;
    if (!heads.ranges.resize(from.groups.size, memoryLeft)) return false;
    for (std::size_t id = 0; id < from.groups.size; ++id) {
        const Group &group = from.groups[id];
        const Range *ranges[2]{};
        for (int bit = 0; bit < branches; ++bit) {
            const std::size_t destination = group.moves[bit].destination;
            if (!destination) continue;
            const Range &range = tails.ranges[destination - 1];
            if (range.begin == range.end) continue;
            ranges[bit] = &range;
            for (std::size_t i = range.begin; i < range.end; ++i) index[bit][tails.answers[i].visit.geometry()] = i + 1;
        }
        const std::size_t begin = heads.answers.size;
        if (ranges[0] || ranges[1]) {
            for (std::size_t at = group.begin; at < group.end; ++at) {
                if (!(at & 32767)) progress(visited);
                const Visit<Word> visit = from.visits[at];
                DecisionDiagram::Edge edges[2]{};
                for (int bit = 0; bit < branches; ++bit) {
                    if (!ranges[bit]) continue;
                    const Range &target = *ranges[bit];
                    const Move &move = group.moves[bit];
                    const int balance = visit.balance() + move.budgetGain;
                    FrontierStep::Transition next[2];
                    const int n = choices<resolvesCell>(move, visit.geometry(), balance, clickWeight, layer, frontiers, next, memoryLeft);
                    if (n < 0) return false;
                    for (int i = 0; i < n; ++i) {
                        const std::size_t slot = index[bit][next[i].state];
                        if (slot <= target.begin || slot > target.end) continue;
                        const Answer<Word> &answer = tails.answers[slot - 1];
                        DecisionDiagram::Edge edge = answer.clicks;
                        const int remainingBalance = balance - clickWeight * next[i].cost;
                        // 正推只保留最大余额。由余额更小的前驱进入时，重新筛选衔接的雷图。
                        if (remainingBalance < answer.visit.balance()) edge = values.within(edge, bvNodes, {target.bv, 0}, remainingBalance, weights, output, memoryLeft);
                        if (edge.node) {
                            edge.value += next[i].cost;
                            edges[bit] = values.minimum(edges[bit], edge, output, memoryLeft);
                        }
                    }
                }
                const DecisionDiagram::Edge edge = step.variable < 0 ? edges[0] : values.choice(step.variable, edges[0], edges[1], output, memoryLeft);
                if (output.full || (edge.node && !heads.answers.push_back({visit, edge}, memoryLeft))) return false;
            }
        }
        heads.ranges[id] = {begin, heads.answers.size, group.bv};
    }
    return true;
}

void ThrPJointFilter::Clicks::collect(const MineGraph::Result &mines, const vector<DecisionDiagram::Node> &bvNodes,
                                    const vector<DecisionDiagram::Node> &clickNodes, int variable, std::uint32_t legal,
                                    DecisionDiagram::Edge bv, DecisionDiagram::Edge clicks, ThrPCells<2> layout, vector<ThrPLayout<2>> &matches) {
    if (!legal || !clicks.node) return;
    if (variable == (int)mines.variables.size) {
        matches.push_back({layout, (std::uint16_t)bv.value, (std::uint16_t)clicks.value});
        return;
    }
    const int cell = mines.variables[variable].cell;
    const MineGraph::Node &node = mines.nodes[legal];
    DecisionDiagram values;
    collect(mines, bvNodes, clickNodes, variable + 1, node.next[0], values.branch(bvNodes, bv, variable, false), values.branch(clickNodes, clicks, variable, false), layout, matches);
    layout.set(cell);
    collect(mines, bvNodes, clickNodes, variable + 1, node.next[1], values.branch(bvNodes, bv, variable, true), values.branch(clickNodes, clicks, variable, true), layout, matches);
}

bool ThrPJointFilter::FrontierStep::State::operator==(const State &other) const {
    return reachable == other.reachable && count == other.count && std::equal(terms, terms + count, other.terms);
}

std::size_t ThrPJointFilter::FrontierStep::State::hash() const {
    std::uint64_t value = reachable;
    for (int i = 0; i < count; ++i) value = (value ^ terms[i]) * 0x9e3779b185ebca87ULL;
    return value ^ (value >> 32);
}

bool ThrPJointFilter::FrontierStep::Pool::clear(std::uint64_t &memoryLeft) {
    if (!states.resize(1, memoryLeft)) return false;
    states[0] = {};
    index.clear();
    return index.emplace(states[0], 0, memoryLeft);
}

bool ThrPJointFilter::FrontierStep::project(const ThrPGeometry<2> &geometry, const int *scan, const ThrPCells<2> &relevant, const ThrPCells<2> &active, const ThrPCells<2> &opened, Layer *layers) {
    constexpr int n = cells;
    int rank[n];
    int count = 0;
    for (int i = 0; i < n; ++i)
        if (relevant.test(scan[i])) rank[scan[i]] = count++;
    const ThrPCells<2> *adjacent = geometry.adjacent;
    for (int i = 0; i < n; ++i) {
        Layer &layer = layers[i];
        layer.transitions.size = 0;
        if (!relevant.test(scan[i])) continue;
        layer.contacts = layer.activations = layer.revealedCenters = 0;
        const int at = rank[scan[i]];
        bool fits = true;
        (adjacent[scan[i]] & relevant).forEachSetBit([&](int cell) {
            const int offset = rank[cell] - at - 1;
            if (offset < 0) return;
            if (offset >= contactBits) { fits = false; return; }
            layer.contacts |= 1U << offset;
            if (active.test(cell)) layer.activations |= 1U << offset;
        });
        if (!fits) return false;
        (opened & relevant).forEachSetBit([&](int cell) {
            const int offset = rank[cell] - at - 1;
            if (offset >= 0 && offset < contactBits) layer.revealedCenters |= 1U << offset;
        });
    }
    return true;
}

ThrPJointFilter::FrontierStep::Transition ThrPJointFilter::FrontierStep::compute(std::uint32_t id, Cell cell, Layer &layer, Pool &pool,
                                                                            std::uint64_t &memoryLeft) {
    const bool active = cell == Cell::Active || cell == Cell::RevealedCenter;
    State out;
    const int cost = advance(pool.states[id], active ? layer.contacts : layer.activations, cell, layer.revealedCenters, out);
    if (cost < 0) return {0, -1};
    std::uint32_t next;
    if (const std::uint32_t *known = pool.index.find(out)) next = *known;
    else {
        next = pool.states.size;
        // 转移记录的低 24 位保存几何状态编号加 1。
        if (next >= stateIdMask || !pool.states.push_back(out, memoryLeft) || !pool.index.emplace(out, next, memoryLeft)) return {0, -1};
    }
    vector<std::uint32_t> &transitions = layer.transitions;
    const std::size_t at = id * cellKinds + (int)cell;
    if (at >= transitions.size) {
        const std::size_t start = transitions.size;
        if (!transitions.resize(at + 1, memoryLeft)) return {0, -1};
        std::fill(transitions.data + start, transitions.data + transitions.size, 0);
    }
    transitions[at] = (next + 1) | ((unsigned)cost << stateIdBits);
    return {next, cost};
}

int ThrPJointFilter::FrontierStep::advance(const State &state, std::uint16_t future, Cell cell, std::uint16_t revealedCenters, State &out) {
    const bool active = cell == Cell::Active || cell == Cell::RevealedCenter;
    const bool reached = state.reachable & 1;
    bool touched = reached;
    std::uint16_t reachable = state.reachable >> 1;
    int charge = 0;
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
        if (out.count == maxTerms) return -1;
        out.terms[out.count++] = terms[i];
    }
    std::sort(out.terms, out.terms + out.count);
    return charge;
}

std::size_t ThrPJointFilter::DecisionDiagram::KeyHash::operator()(const Key &key) const {
    const std::uint64_t pair = (std::uint64_t)key.low.node << 32 | key.high.node;
    return splitmix64(pair ^ (key.low.value * 0x9e3779b97f4a7c15ULL) ^ (key.high.value * 0xd1b54a32d192ed03ULL) ^ key.variable);
}

std::uint64_t ThrPJointFilter::DecisionDiagram::Tables::release() {
    const std::uint64_t bytes = index.allocatedBytes() + minima.allocatedBytes() + limits.allocatedBytes();
    index = {};
    minima = {};
    limits = {};
    return bytes;
}

bool ThrPJointFilter::DecisionDiagram::Build::clear(std::uint64_t &memoryLeft) {
    if (!nodes.resize(2, memoryLeft)) return false;
    nodes[0] = {{{0, 0}, {0, 0}}, cells, 0, 0};
    nodes[1] = {{{1, 0}, {1, 0}}, cells, 0, 0};
    tables.index.clear();
    tables.minima.clear();
    tables.limits.clear();
    full = false;
    return true;
}

ThrPJointFilter::DecisionDiagram::Edge ThrPJointFilter::DecisionDiagram::intern(int variable, Edge safe, Edge mine, Build &build,
                                                                           std::uint64_t &memoryLeft) {
    if (build.full) return {0, 0};
    const int common = !safe.node ? mine.value : !mine.node ? safe.value : std::min(safe.value, mine.value);
    if (safe.node) safe.value -= common;
    if (mine.node) mine.value -= common;
    const Key key{safe, mine, variable};
    FlatHashTable<Key, std::uint32_t, KeyHash> &index = build.tables.index;
    if (const std::uint32_t *known = index.find(key)) return {*known, common};
    vector<Node> &nodes = build.nodes;
    const int minimum = !safe.node ? mine.value + nodes[mine.node].minimum
        : !mine.node ? safe.value + nodes[safe.node].minimum
        : std::min(safe.value + nodes[safe.node].minimum, mine.value + nodes[mine.node].minimum);
    const int maximum = std::max(safe.value + nodes[safe.node].maximum, mine.value + nodes[mine.node].maximum);
    const std::uint32_t id = nodes.size;
    if (nodes.size > std::numeric_limits<std::uint32_t>::max() || !nodes.push_back({{safe, mine}, variable, minimum, maximum}, memoryLeft)
            || !index.emplace(key, id, memoryLeft)) {
        build.full = true;
        return {0, 0};
    }
    return {id, common};
}

ThrPJointFilter::DecisionDiagram::Edge ThrPJointFilter::DecisionDiagram::merge(Edge a, Edge b, Build &build, std::uint64_t &memoryLeft) {
    if (build.full) return {0, 0};
    if (a.node > b.node) std::swap(a, b);
    const int common = std::min(a.value, b.value);
    a.value -= common;
    b.value -= common;
    const Key key{a, b, 0};
    if (const Edge *found = build.tables.minima.find(key)) {
        Edge result = *found;
        result.value += common;
        return result;
    }
    const vector<Node> &nodes = build.nodes;
    const int variable = std::min(nodes[a.node].variable, nodes[b.node].variable);
    const Edge safe = minimum(branch(nodes, a, variable, false), branch(nodes, b, variable, false), build, memoryLeft);
    const Edge mine = minimum(branch(nodes, a, variable, true), branch(nodes, b, variable, true), build, memoryLeft);
    Edge edge = choice(variable, safe, mine, build, memoryLeft);
    if (!build.full && build.tables.minima.size() < operationCacheLimit) build.tables.minima.emplace(key, edge, memoryLeft);
    if (edge.node) edge.value += common;
    return edge;
}

ThrPJointFilter::DecisionDiagram::Edge ThrPJointFilter::DecisionDiagram::filter(Edge clicks, const vector<Node> &threeBV, Edge bv, int balance, Weights weights,
                                                                           Build &build, std::uint64_t &memoryLeft) {
    if (build.full) return {0, 0};
    const vector<Node> &nodes = build.nodes;
    const Node &d = nodes[clicks.node], &b = threeBV[bv.node];
    const Key key{{clicks.node, 0}, {bv.node, 0}, balance};
    if (const Edge *found = build.tables.limits.find(key)) {
        Edge result = *found;
        if (result.node) result.value += clicks.value;
        return result;
    }
    const int variable = std::min(d.variable, b.variable);
    const Edge base{clicks.node, 0}, remaining{bv.node, 0};
    const Edge safe = within(branch(nodes, base, variable, false), threeBV, branch(threeBV, remaining, variable, false), balance, weights, build, memoryLeft);
    const Edge mine = within(branch(nodes, base, variable, true), threeBV, branch(threeBV, remaining, variable, true), balance, weights, build, memoryLeft);
    Edge result = choice(variable, safe, mine, build, memoryLeft);
    if (!build.full && build.tables.limits.size() < operationCacheLimit) build.tables.limits.emplace(key, result, memoryLeft);
    if (result.node) result.value += clicks.value;
    return result;
}

} // 命名空间 mss
