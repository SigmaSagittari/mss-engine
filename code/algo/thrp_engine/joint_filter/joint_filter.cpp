#include "algo/thrp_engine/joint_filter/joint_filter.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <deque>
#include <limits>

#include "algo/thrp_engine/base/scoring.h"
#include "algo/thrp_engine/base/topology.h"
#include "core/assert.h"
#include "core/datastructure/flat_hashtable.h"
#include "core/datastructure/hash.h"

namespace mss::thrp {

struct JointFilter::Workspace {
    // first、last 是本雷位被读取的闭区间；slot 只在该区间占用。
    struct Variable {
        int cell, first, last, slot;
    };
    // 危险：扫描顺序选定后，order 只写格号和零区覆盖标记。schedule 写其余字段，邻位只读前 count 项。
    struct Step {
        int cell, end, digit, hidden, fixedNear, own;
        bool mine, paid, covered;
        int neighbors[8], count;
        mss::size_t expireBegin, expireEnd, groupBegin, groupEnd;
    };
    // 雷位图的根编号为零表示没有相容雷图，编号 1 表示合法终点。
    struct Graph {
        struct Node {
            unsigned next[2];
        };
        Topology topology;
        vector<int> rank, fixed, expires, groups;
        vector<Variable> variables;
        vector<Step> steps;
        vector<Node> nodes;
        unsigned root;
        int width, knownBV;

        void release(std::uint64_t &memoryLeft) {
            memoryLeft +=
                fixed.release() + expires.release() + groups.release() + variables.release() + steps.release() + nodes.release();
        }
    } graph;
    struct Ordering {
        // 危险：每步重填未来邻格，只有 ids 的前 count 项有效。
        struct Uses {
            int ids[8], count;
            bool grouped;
        };
        vector<char> keep, seen, covered;
        vector<int> queue, cells, delta, live, slot;
        vector<Uses> uses;
        vector<Variable> vars;
        void release(std::uint64_t &memoryLeft) {
            memoryLeft += keep.release() + seen.release() + covered.release() + queue.release() + cells.release() + delta.release() +
                          live.release() + slot.release() + uses.release() + vars.release();
        }
    } ordering;
    vector<int> state;
    std::uint64_t begin(int rows, int cols, std::uint64_t limit) {
        if (graph.topology.rows() != rows || graph.topology.cols() != cols || retained > limit) discard();
        return limit - retained;
    }
    void releaseBuild(std::uint64_t &left) {
        ordering.release(left);
        placement.release(left);
    }
    void finish(bool keep, std::uint64_t limit, std::uint64_t left) {
        graph.release(left);
        bv.release(left);
        output.release(left);
        left += path.release() + mines.release();
        if (keep) retained = limit - left;
        else discard();
    }
    std::uint64_t retained;
    Workspace() : retained(0) {}
    void discard() {
        graph.rank.release();
        graph.topology.release();
        state.release();
        retained = 0;
    }
    // 残局按剩余约束复用后缀，显式批按两条子边复用后缀。两者共用分层栈和查重表。
    struct Placement {
        struct Level {
            mss::size_t begin, end;
            int branch;
            unsigned *slot;
            Graph::Node node;
            Level() : begin(0), end(0), branch(-1), slot(nullptr), node{} {}
        };
        struct Equation {
            int need, free, first, last;
            Equation() : need(0), free(0), first(-1), last(-1) {}
        };

        vector<Equation> equations;
        vector<Level> levels;
        using Memo = FlatHashTable<U128, unsigned, U128Hash>;
        std::deque<Memo> memo;
        vector<int> active;

        bool resize(int depth, std::uint64_t &left) {
            if (!levels.resize(depth, left)) return false;
            // 双端队列按层对象估算，层内的表和向量按实际分配扣减。
            const std::uint64_t bytes = 1ULL * depth * sizeof(memo[0]);
            if (bytes > left) return false;
            left -= bytes;
            memo.resize(depth);
            return true;
        }
        void release(std::uint64_t &memoryLeft) {
            memoryLeft += memo.size() * sizeof(memo[0]);
            for (Memo &layer : memo)
                memoryLeft += layer.release();
            memo.clear();
            memoryLeft += equations.release() + levels.release() + active.release();
        }
    } placement;

    struct DecisionDiagram {

        struct Weights {
            long long bv, click;
        };

        struct Node;
        struct Edge {
            unsigned int node; // 决策图节点下标。0 无可行雷图，1 后缀取常数。
            int value;         // 一份雷位分配的结果等于沿路径累加的边权。
            bool operator==(const Edge &) const = default;
            Edge branch(const vector<Node> &nodes, int variable, bool mine) const {
                const Node &current = nodes[node];
                if (current.variable != variable) return *this;
                Edge next = current.branches[mine];
                if (next.node) next.value += value;
                return next;
            }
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
            unsigned long long operator()(const Key &key) const {
                const unsigned long long pair = ((unsigned long long)key.low.node << 32) | key.high.node;
                return splitmix64(pair ^ (key.low.value * 0x9e3779b97f4a7c15ULL) ^ (key.high.value * 0xd1b54a32d192ed03ULL) ^
                                  key.variable);
            }
        };

        // 两个节点归一化后，最小值只依赖边权差，门槛筛选只依赖余额。
        struct Pair {
            unsigned a, b, low, high;
            bool operator==(const Pair &) const = default;
            struct Hash {
                unsigned long long operator()(Pair p) const {
                    return splitmix64((((unsigned long long)(p.a) << 32) | p.b) ^
                                      ((((unsigned long long)(p.high) << 32) | p.low) * 0x9e3779b97f4a7c15ULL));
                }
            };
        };
        struct Frame {
            Edge a, b, safe;
            long long balance;
            Pair key;
            int variable, offset;
            bool second;
        };
        struct Cached {
            Pair key;
            Edge value;
        };
        struct Tables {
            vector<Frame> stack;
            FlatHashTable<Key, unsigned int, KeyHash> index;
            // minima 按雷图取两个点击数函数的最小值，limits 按剩余预算筛选雷图。
            vector<Workspace::DecisionDiagram::Cached> minima, limits;

            void release(std::uint64_t &memoryLeft) {
                memoryLeft += stack.release() + index.release() + minima.release() + limits.release();
            }
        };

        vector<Node> nodes;
        Tables tables;
        Edge root;
        bool reset(std::uint64_t &memoryLeft) {
            root = {};
            if (!nodes.resize(2, memoryLeft)) return false;
            nodes[0] = {{{0, 0}, {0, 0}}, std::numeric_limits<int>::max(), 0, 0};
            nodes[1] = {{{1, 0}, {1, 0}}, std::numeric_limits<int>::max(), 0, 0};
            return true;
        }
        void release(std::uint64_t &memoryLeft) {
            tables.release(memoryLeft);
            memoryLeft += nodes.release();
        }
    } bv, output;
    using Edge = DecisionDiagram::Edge;

    struct FrontierStep {
        enum class Cell : unsigned char { Passive, Number, Mine, Active, RevealedCenter };
        struct Layer {
            mss::size_t offset;
            int rank;
            bool active;
            Layer() : offset(0), rank(-1), active(false) {}
        };
        struct Transition {
            unsigned state;
            int cost;
        };
        // 危险：扩容只写 epoch。首次访问本轮状态时将各费用置为 -1，命中后才读后继编号。
        struct Cache {
            int epoch;
            Transition edges[5];
        };
        vector<char> shown;
        // 各层依次保存接触格、可激活格和已揭格，每张位图占 words 个字。
        vector<unsigned long long> masks;
        vector<Layer> layers;
        vector<Cache> transitions;
        int words;
        vectorPool<unsigned long long> terms;
        vector<vectorPool<unsigned long long>::vector> states;
        // 探测槽只存状态号，冲突时直接比较池内的完整前沿。
        vector<unsigned> index;
        unsigned long long hash(const unsigned long long *row, int length) const {
            unsigned long long h = length;
            for (int i = 0; i < length; ++i) h = (h ^ row[i]) * 0x9e3779b97f4a7c15ULL;
            return splitmix64(h);
        }
        void release(std::uint64_t &memoryLeft) {
            memoryLeft += masks.release() + layers.release() + shown.release() + transitions.release() + terms.data.release() +
                          states.release() + index.release();
        }
    } geometry;
    using Cell = FrontierStep::Cell;
    using Transition = FrontierStep::Transition;

    struct LayoutHash {
        U128 key(unsigned legal, unsigned frontier, const unsigned long long *bits, int words) const {
            if (words <= 1) return {words ? bits[0] : 0, ((std::uint64_t)legal << 32) | frontier};
            U128Hasher hash;
            hash.mix(legal, frontier);
            for (int w = 0; w < words; ++w) hash.mix(bits[w]);
            return hash.finalize();
        }
        std::uint64_t operator()(U128 key) const { return splitmix64(key.lo ^ (key.hi * 0x9e3779b97f4a7c15ULL)); }
    };

    struct Walk {
        using Memo = FlatHashTable<U128, Edge, LayoutHash>;
        struct Frame {
            unsigned legal, frontier;
            Edge *slot;
            Edge safe;
            int at, v, phase, cost;
        };
        vector<Frame> stack;
        vector<unsigned long long> bits;
        std::deque<Memo> memo;
        void release(std::uint64_t &memoryLeft) {
            memoryLeft += memo.size() * sizeof(memo[0]);
            for (Memo &layer : memo)
                memoryLeft += layer.release();
            memo.clear();
            memoryLeft += bits.release() + stack.release();
        }
    } walk;

    // 正推按合法后缀、3BV 后缀及仍在使用的雷位分组。同组同前沿只需传播最大余额。
    // 倒推重新接合每条前驱边，必要时按该前驱的实际余额裁剪后缀。

    // variable 为 -1 时只结算当前格，through 是进入下一步之前需要清退雷位的最后一层。
    struct Action {
        int at, through, variable;
        bool resolve;
    };
    // destination 为后继组号加一，零表示当前分支不可达。
    struct Move {
        mss::size_t destination;
        int gain, future;
        Cell skip, take;
    };
    struct Group {
        mss::size_t begin, end;
        unsigned bv;
        Move moves[2];
    };
    // 危险：仅对可达雷位分支写前驱链，正推由链头遍历已写入的分支。
    struct Source {
        mss::size_t previous[2];
    };
    template <class Money>
    struct Visit {
        unsigned state;
        Money balance;
    };
    template <class Money>
    struct Level {
        vector<Group> groups;
        vector<Visit<Money>> visits;
        vector<std::uint32_t> packed;
        mss::size_t size() const { return visits.size + packed.size; }
        Visit<Money> at(mss::size_t i) const {
            if (!packed.size) return visits[i];
            const std::uint32_t v = packed[i];
            return {v & 0xffffffu, (int)(v >> 24) - 128};
        }
        unsigned long long release() { return groups.release() + visits.release() + packed.release(); }
    };
    struct Range {
        mss::size_t begin, end;
        unsigned bv;
    };
    template <class Money>
    struct Answer {
        Visit<Money> visit;
        Edge clicks;
    };
    template <class Money>
    struct Answers {
        vector<Range> ranges;
        vector<Answer<Money>> answers;
    };

    struct Clicks {
        vector<Action> scan;
        vector<mss::size_t> index[2];
        void release(std::uint64_t &memoryLeft) { memoryLeft += scan.release() + index[0].release() + index[1].release(); }
    } clicks;
    template <class Money>
    struct History {
        std::deque<Level<Money>> layers;
        vector<Visit<Money>> pending;
        Answers<Money> answers[2];
        void release(std::uint64_t &memoryLeft) {
            memoryLeft += layers.size() * sizeof(layers[0]);
            for (Level<Money> &layer : layers)
                memoryLeft += layer.release();
            layers.clear();
            memoryLeft += pending.release();
            for (Answers<Money> &a : answers)
                memoryLeft += a.answers.release() + a.ranges.release();
        }
    };
    History<int> compact;
    History<long long> large;
    // 相邻两层交替使用，布局 i 的雷位图从第 i * words 个字开始。
    struct Links {
        struct Layout {
            unsigned legal, frontier;
        };
        vector<unsigned long long> pools[2];
        vector<Layout> layouts[2];
        vector<mss::size_t> sources;
        vector<Source> origins;
        vector<mss::size_t> ids;
        void release(std::uint64_t &memoryLeft) {
            memoryLeft += layouts[0].release() + layouts[1].release() + sources.release() + origins.release() + ids.release() +
                          pools[0].release() + pools[1].release();
        }
    } links;
    struct Frame {
        unsigned legal;
        Edge value, clicks;
        int at, mineCount;
    };
    vector<Frame> path;
    vector<int> mines;
};

template <bool Cancellable, class Graph, class Placement>
bool JointFilter::place(Cancellation *task, Graph &g, Placement &p, const probability::ObservedBoard::Result &board, const vector<int> &status,
                        std::uint64_t &memoryLeft) {
    using Level = Workspace::Placement::Level;
    using Equation = Workspace::Placement::Equation;
    vector<Equation> &equations = p.equations;
    vector<Level> &levels = p.levels;
    vector<int> &active = p.active;

    g.root = 0;
    if (!equations.resize(status.size, memoryLeft) || !p.resize(g.variables.size, memoryLeft)) return false;
    std::fill_n(equations.data, equations.size, Equation{});
    std::fill_n(levels.data, levels.size, Level{});
    for (int c = 0; c < (int)status.size; ++c) {
        if (status[c] > 8) continue;
        Equation &e = equations[c];
        e.need = status[c];
        for (int j : g.topology.adjacent(c)) {
            if (status[j] == (int)probability::ObservedBoard::CellState::ForcedMine) --e.need;
            if (status[j] != (int)probability::ObservedBoard::CellState::Hidden) continue;
            int v = g.rank[j];
            if (e.first < 0 || v < e.first) e.first = v;
            e.last = std::max(e.last, v);
            ++e.free;
        }
        if (e.need < 0 || e.need > e.free) return true;
        for (int i = e.first + 1; i <= e.last; ++i)
            ++levels[i].end;
    }
    mss::size_t total = 0;
    for (int i = 0; i < levels.size; ++i) {
        Level &l = levels[i];
        l.begin = total;
        total += l.end;
        l.end = l.begin;
    }
    if (!active.resize(total, memoryLeft)) return false;
    for (int c = 0; c < (int)status.size; ++c)
        for (int i = equations[c].first + 1; i <= equations[c].last; ++i)
            active[levels[i].end++] = c;
    if (!g.nodes.resize(2, memoryLeft)) return false;
    g.nodes[0] = g.nodes[1] = {};
    int left = board.totalMines - (int)g.fixed.size;
    const int n = (int)levels.size;
    int at = 0;
    unsigned result = 0;
    unsigned visits = 0;
    while (at >= 0) {
        if constexpr (Cancellable)
            if (!(++visits & 2047) && !task->running()) return false;
        if (at == n || (levels[at].branch < 0 && (left < 0 || left > n - at))) {
            result = at == n && left == 0;
            --at;
            continue;
        }
        Level &l = levels[at];
        span<const int> neighbors = g.topology.adjacent(g.variables[at].cell);
        if (l.branch < 0) {
            U128Hasher hash;
            hash.mix(left);
            for (mss::size_t i = l.begin; i < l.end; ++i)
                hash.mix(equations[active[i]].need);
            l.slot = p.memo[at].getOrInsert(hash.finalize(), memoryLeft);
            if (!l.slot) return false;
            if (*l.slot) {

                result = *l.slot == 1 ? 0 : *l.slot;
                --at;
                continue;
            }
        } else {
            left += l.branch;
            for (int c : neighbors)
                if (equations[c].first >= 0) {
                    equations[c].need += l.branch;
                    ++equations[c].free;
                }
            l.node.next[l.branch] = result;
        }
        if (++l.branch == 2) {
            l.branch = -1;
            if (!l.node.next[0] && !l.node.next[1]) {
                *l.slot = 1;
                result = 0;
            } else {
                if (g.nodes.size > std::numeric_limits<unsigned>::max()) return false;
                *l.slot = result = g.nodes.size;
                if (!g.nodes.push_back(l.node, memoryLeft)) return false;
            }
            --at;
            continue;
        }
        bool valid = true;
        for (int c : neighbors) {
            Equation &e = equations[c];
            if (e.first < 0) continue;
            e.need -= l.branch;
            --e.free;
            valid &= e.need >= 0 && e.need <= e.free;
        }
        result = 0;
        left -= l.branch;
        if (valid) ++at;
    }
    g.root = result;
    return true;
}

// 已揭零区若仍接触未揭格，整块参加连通性计算。其余已完成的 3BV 直接计入根边权。
template <class Graph, class Ordering>
bool JointFilter::order(Graph &g, Ordering &o, const vector<int> &state, int mines, int minimum, Ratio minThrP,
                        std::uint64_t &memoryLeft) {
    using Variable = Workspace::Variable;
    const int n = (int)state.size, rows = g.topology.rows(), cols = g.topology.cols();
    vector<char> &keep = o.keep, &seen = o.seen, &covered = o.covered;
    vector<int> &queue = o.queue, &cells = o.cells, &delta = o.delta;
    if (!keep.resize(n, memoryLeft) || !seen.resize(n, memoryLeft) || !covered.resize(n, memoryLeft) ||
        !delta.resize(n + 1, memoryLeft))
        return false;
    std::fill_n(keep.data, n, 0);
    std::fill_n(seen.data, n, 0);
    std::fill_n(covered.data, n, 0);
    cells.clear();
    g.fixed.clear();
    g.knownBV = 0;
    int maximum = n - mines;
    auto hidden = [&](int i) {
        return state[i] == (int)probability::ObservedBoard::CellState::Hidden ||
               state[i] == (int)probability::ObservedBoard::CellState::ForcedSafe;
    };
    for (int i = 0; i < n; ++i) {
        if (state[i] == (int)probability::ObservedBoard::CellState::ForcedMine)
            if (!g.fixed.push_back(i, memoryLeft)) return false;
        if (hidden(i)) {
            keep[i] = 1;
            for (int j : g.topology.adjacent(i))
                keep[j] = 1;
        }
    }
    for (int i = 0; i < n; ++i)
        if (!state[i] && !seen[i]) {
            queue.clear();
            if (!queue.push_back(i, memoryLeft)) return false;
            seen[i] = 1;
            bool touches = false;
            ++maximum;
            for (int k = 0; k < queue.size; ++k) {
                touches |= keep[queue[k]];
                if (!covered[queue[k]]) {
                    --maximum;
                    covered[queue[k]] = 1;
                }
                for (int j : g.topology.adjacent(queue[k])) {
                    if (!covered[j]) {
                        --maximum;
                        covered[j] = 1;
                    }
                    if (!state[j] && !seen[j]) {
                        seen[j] = 1;
                        if (!queue.push_back(j, memoryLeft)) return false;
                    }
                }
            }
            if (touches)
                for (int j = 0; j < queue.size; ++j)
                    keep[queue[j]] = 1;
            else
                ++g.knownBV;
        }
    // 每个已揭零区至多贡献一个 3BV，边缘格不再单计。后续揭零只会降低这个上界。
    if (!minThrP.reached(maximum, minimum)) {
        g.steps.clear();
        return true;
    }
    for (int i = 0; i < n; ++i)
        if (state[i] > 0 && state[i] <= 8) {
            if (!keep[i])
                g.knownBV += !covered[i];
            else {
                int count = 0;
                for (int j : g.topology.adjacent(i))
                    count += state[j] > 8;
                if (count - state[i] >= 2)
                    for (int j : g.topology.adjacent(i))
                        if (state[j] == (int)probability::ObservedBoard::CellState::ForcedMine) keep[j] = 1;
            }
        }
    for (int i = 0; i < n; ++i)
        if (keep[i])
            if (!cells.push_back(i, memoryLeft)) return false;
    const int length = (int)cells.size;
    if (!g.steps.resize(length, memoryLeft)) return false;
    vector<int> &rank = g.rank;
    vector<Variable> &vars = o.vars;
    unsigned long long best = ~0ULL;
    for (int d = 0; d < 8; ++d) {
        int next = 0;
        for (int k = 0; k < n; ++k) {
            int y = d & 4 ? k % rows : k / cols, x = d & 4 ? k / rows : k % cols;
            int cell = (d & 1 ? rows - 1 - y : y) * cols + (d & 2 ? cols - 1 - x : x);
            if (keep[cell]) rank[cell] = next++;
        }
        vars.clear();
        std::fill_n(delta.data, length + 1, 0);
        for (int ci = 0; ci < length; ++ci)
            if (int c = cells[ci]; state[c] == (int)probability::ObservedBoard::CellState::Hidden) {
                int first = rank[c], last = first;
                for (int j : g.topology.adjacent(c))
                    if (hidden(j)) {
                        first = std::min(first, rank[j]);
                        last = std::max(last, rank[j]);
                    }
                if (!vars.push_back({c, first, last, -1}, memoryLeft)) return false;
                ++delta[first];
                --delta[last + 1];
            }
        int width = 0, live = 0;
        unsigned long long work = 0;
        for (int i = 0; i < length; ++i) {
            live += delta[i];
            width = std::max(width, live);
            // 越靠后，需衔接的前驱越多。同宽时优先让前沿尽早收窄。
            work += (unsigned long long)live * live * (length + i);
        }
        if (d && (width > g.width || (width == g.width && work >= best))) continue;
        best = work;
        g.width = width;
        for (int ci = 0; ci < length; ++ci) {
            int i = cells[ci];
            g.steps[rank[i]].cell = i;
            g.steps[rank[i]].covered = covered[i];
        }
        if (!g.variables.resize(vars.size, memoryLeft)) return false;
        std::copy_n(vars.data, vars.size, g.variables.data);
    }
    std::fill_n(rank.data, n, -1);
    for (int i = 0; i < length; ++i)
        rank[g.steps[i].cell] = i;
    if (g.variables.size > 1)
        std::sort(g.variables.data, g.variables.data + g.variables.size,
                  [&](Variable a, Variable b) { return a.first != b.first ? a.first < b.first : rank[a.cell] < rank[b.cell]; });
    for (int i = 0; i < (int)g.variables.size; ++i)
        rank[g.variables[i].cell] = i;
    return true;
}

// 每个位从第一次使用保留到最后一次使用。已扫过且未来影响完全相同的变量只需保留雷数。
template <class Graph, class Ordering>
bool JointFilter::schedule(Graph &g, Ordering &o, const vector<int> &state, const DynamicBitset *paid,
                           std::uint64_t &memoryLeft) {
    using Step = Workspace::Step;
    using Variable = Workspace::Variable;
    using Uses = Workspace::Ordering::Uses;
    vector<int> &live = o.live, &slot = o.slot;
    if (!live.resize(g.width, memoryLeft) || !slot.resize(state.size, memoryLeft)) return false;
    std::fill_n(live.data, live.size, -1);
    std::fill_n(slot.data, slot.size, -1);
    vector<int> &rank = g.rank;
    for (int i = 0; i < (int)g.steps.size; ++i)
        rank[g.steps[i].cell] = i;
    vector<Uses> &uses = o.uses;
    if (!uses.resize(g.width, memoryLeft)) return false;
    int v = 0;
    for (int i = 0; i < (int)g.steps.size; ++i) {
        Step &s = g.steps[i];
        int c = s.cell;
        s.expireBegin = g.expires.size;
        for (int j = 0; j < g.width; ++j) {
            Uses &u = uses[j];
            u.count = 0;
            u.grouped = false;
            if (live[j] < 0) continue;
            const Variable &a = g.variables[live[j]];
            if (a.last < i) {
                live[j] = -1;
                if (!g.expires.push_back(j, memoryLeft)) return false;
                continue;
            }
            if (rank[a.cell] >= i) continue;
            for (int k : g.topology.adjacent(a.cell))
                if ((state[k] == (int)probability::ObservedBoard::CellState::Hidden ||
                     state[k] == (int)probability::ObservedBoard::CellState::ForcedSafe) &&
                    rank[k] >= i)
                    u.ids[u.count++] = k;
        }
        s.expireEnd = g.expires.size;
        s.groupBegin = g.groups.size;
        for (int j = 0; j < g.width; ++j) {
            const Uses &u = uses[j];
            if (!u.count || u.grouped) continue;
            bool first = true;
            for (int k = j + 1; k < g.width; ++k) {
                Uses &b = uses[k];
                if (b.grouped || b.count != u.count || !std::equal(u.ids, u.ids + u.count, b.ids)) continue;
                if (first && !g.groups.push_back(j, memoryLeft)) return false;
                first = false;
                if (!g.groups.push_back(k, memoryLeft)) return false;
                b.grouped = true;
            }
            if (!first && !g.groups.push_back(-1, memoryLeft)) return false;
        }
        s.groupEnd = g.groups.size;
        while (v < (int)g.variables.size && g.variables[v].first == i) {
            Variable &a = g.variables[v];
            int j = (int)(std::find(live.data, live.data + live.size, -1) - live.data);
            slot[a.cell] = a.slot = j;
            live[j] = v++;
        }
        s.end = v;
        s.digit = state[c];
        s.mine = state[c] == (int)probability::ObservedBoard::CellState::ForcedMine;
        s.paid = paid && paid->test(c);
        s.own = slot[c];
        s.hidden = s.fixedNear = s.count = 0;
        for (int j : g.topology.adjacent(c)) {
            s.hidden += state[j] > 8;
            s.fixedNear += state[j] == (int)probability::ObservedBoard::CellState::ForcedMine;
            if ((state[c] == (int)probability::ObservedBoard::CellState::Hidden ||
                 state[c] == (int)probability::ObservedBoard::CellState::ForcedSafe) &&
                state[j] == (int)probability::ObservedBoard::CellState::Hidden)
                s.neighbors[s.count++] = slot[j];
        }
    }
    return true;
}

template <bool Cancellable, class Graph>
bool JointFilter::build(Cancellation *task, Graph &g, vector<int> &state, Position::State &position,
                        Position::Pool &positions, Ratio minThrP, std::uint64_t &memoryLeft) {
    const probability::ObservedBoard::Result &board = position.board;
    int rows = board.cells.rows(), cols = board.cells.cols(), n = rows * cols;
    if (!g.topology.reset(rows, cols, memoryLeft) || !g.rank.resize(n, memoryLeft) || !state.resize(n, memoryLeft)) return false;
    Workspace::Ordering &ordering = getWorkspace().ordering;
    Workspace::Placement &p = getWorkspace().placement;
    for (int i = 0; i < n; ++i) {
        state[i] = (int)board.cells[0][i];
        if (state[i] != (int)probability::ObservedBoard::CellState::Hidden || !position.basic.marks.rows()) continue;
        probability::Basic::Mark mark = position.basic.marks[0][i];
        if (mark == probability::Basic::Mark::F) state[i] = (int)probability::ObservedBoard::CellState::ForcedMine;
        if (mark == probability::Basic::Mark::S) state[i] = (int)probability::ObservedBoard::CellState::ForcedSafe;
    }
    // 排序前先合并全局雷数推导出的确定格。只在根筛摆法上限的整数范围内使用概率端点。
    if (position.basic.marks.rows()) {
        const Position::ProbabilityResult probability = Position().analyzeProbability(position, positions);
        if (probability.totalWays > 0 && probability.totalWays <= std::numeric_limits<int>::max()) {
            using Cell = probability::ObservedBoard::CellState;
            Position().safeCells(position, probability, positions.probabilities, [&](int c) { state[c] = (int)Cell::ForcedSafe; });
            Position().mineCells(position, probability, positions.probabilities, [&](int c) { state[c] = (int)Cell::ForcedMine; });
        }
    }
    if (!order(g, ordering, state, board.totalMines, position.clicks() + (position.remainingSafe() > 0), minThrP, memoryLeft)) return false;
    if (!g.steps.size && position.remainingSafe() > 0) {
        g.root = 0;
        return true;
    }
    if (!place<Cancellable>(task, g, p, board, state, memoryLeft)) return false;
    if (!g.root) return true;
    p.release(memoryLeft);
    return schedule(g, ordering, state, &position.usedFlags, memoryLeft);
}

template <class Diagram, class Edge>
bool JointFilter::choice(Diagram &diagram, int variable, Edge safe, Edge mine, Edge &result, std::uint64_t &memoryLeft) {
    vector<Workspace::DecisionDiagram::Node> &nodes = diagram.nodes;
    if (safe == mine) {
        result = safe;
        return true;
    }
    const int common = !safe.node ? mine.value : !mine.node ? safe.value : std::min(safe.value, mine.value);
    if (safe.node) safe.value -= common;
    if (mine.node) mine.value -= common;
    const Workspace::DecisionDiagram::Key key{safe, mine, variable};
    unsigned *known = diagram.tables.index.getOrInsert(key, memoryLeft);
    if (!known) return false;
    if (*known) {
        result = {*known, common};
        return true;
    }
    const int minimum = !safe.node   ? mine.value + nodes[mine.node].minimum
                        : !mine.node ? safe.value + nodes[safe.node].minimum
                                     : std::min(safe.value + nodes[safe.node].minimum, mine.value + nodes[mine.node].minimum);
    const int maximum = std::max(safe.value + nodes[safe.node].maximum, mine.value + nodes[mine.node].maximum);
    if (nodes.size > std::numeric_limits<unsigned>::max()) return false;
    *known = nodes.size;
    if (!nodes.push_back({{safe, mine}, variable, minimum, maximum}, memoryLeft)) return false;
    result = {*known, common};
    return true;
}

// 按雷图取两条策略的较小击数，或按 3BV 后缀和当前余额裁剪。
template <bool filtering, bool Cancellable, class Diagram, class Edge, class Weights>
bool JointFilter::apply(Cancellation *task, Diagram &diagram, Edge a, Edge b, const Diagram &other, long long balance, Weights weights, Edge &answer,
                        std::uint64_t &memoryLeft) {
    using Node = Workspace::DecisionDiagram::Node;
    using Pair = Workspace::DecisionDiagram::Pair;
    using Frame = Workspace::DecisionDiagram::Frame;
    const vector<Node> &nodes = diagram.nodes, &right = other.nodes;
    vector<Frame> &stack = diagram.tables.stack;
    vector<Workspace::DecisionDiagram::Cached> &cache = filtering ? diagram.tables.limits : diagram.tables.minima;
    auto descend = [&](Edge &answer) -> bool {
        int offset;
        if constexpr (filtering) {
            if (!a.node || !b.node) {
                answer = {0, 0};
                return true;
            }
            const Node &clicks = nodes[a.node], &bv = right[b.node];
            balance += weights.bv * b.value - weights.click * a.value;
            if (balance + weights.bv * bv.maximum < weights.click * clicks.minimum) {
                answer = {0, 0};
                return true;
            }
            if (balance + weights.bv * bv.minimum >= weights.click * clicks.maximum) {
                answer = a;
                return true;
            }
            offset = a.value;
            a.value = b.value = 0;
        } else {
            if (!a.node) {
                answer = b;
                return true;
            }
            if (!b.node || (a.node == b.node && a.value <= b.value)) {
                answer = a;
                return true;
            }
            if (a.node == b.node) {
                answer = b;
                return true;
            }
            if (a.node > b.node) std::swap(a, b);
            offset = std::min(a.value, b.value);
            a.value -= offset;
            b.value -= offset;
        }

        unsigned long long delta = filtering ? (unsigned long long)(balance) : (unsigned long long)(a.value - b.value);
        const Pair key{a.node, b.node, unsigned(delta), unsigned(delta >> 32)};
        if (cache.size) {
            const Workspace::DecisionDiagram::Cached &entry = cache[Pair::Hash()(key) & (cache.size - 1)];
            if (entry.key == key) {
                answer = entry.value;
                if (answer.node) answer.value += offset;
                return true;
            }
        }
        int variable = std::min(nodes[a.node].variable, right[b.node].variable);
        if (!stack.push_back({a, b, {}, balance, key, variable, offset, false}, memoryLeft)) return false;
        a = a.branch(nodes, variable, false);
        b = b.branch(right, variable, false);
        return true;
    };
    // 每次未命中时先下行安全边，收齐两支结果才写缓存。
    unsigned visits = 0;
    for (;;) {
        if constexpr (Cancellable)
            if (!(++visits & 4095) && !task->running()) return false;
        mss::size_t depth = stack.size;
        Edge result;
        if (!descend(result)) return false;
        if (stack.size != depth) continue;
        for (;;) {
            if (!stack.size) {
                answer = result;
                return true;
            }
            Frame &f = stack[stack.size - 1];
            if (!f.second) {
                f.safe = result;
                f.second = true;
                a = f.a.branch(nodes, f.variable, true);
                b = f.b.branch(right, f.variable, true);
                balance = f.balance;
                break;
            }
            if (!choice(diagram, f.variable, f.safe, result, result, memoryLeft)) return false;
            // 运算结果允许覆盖，冲突时重新计算。节点唯一表仍保留全部节点。
            if (cache.size < nodes.size * 2) {
                mss::size_t oldSize = cache.size;
                mss::size_t n = std::bit_ceil((unsigned long long)nodes.size * 2);
                if (!cache.resize(n, memoryLeft)) return false;
                for (mss::size_t i = oldSize; i < n; ++i)
                    cache[i] = {};
            }
            cache[Pair::Hash()(f.key) & (cache.size - 1)] = {f.key, result};
            if (result.node) result.value += f.offset;
            --stack.size;
        }
    }
}

template <class Graph, class Frontier>
bool JointFilter::project(const Graph &g, bool clicks, Frontier &geometry, std::uint64_t &memoryLeft) {
    using Layer = Workspace::FrontierStep::Layer;
    vector<Layer> &layers = geometry.layers;
    if (!layers.resize(g.steps.size, memoryLeft)) return false;
    std::fill_n(layers.data, layers.size, Layer{});
    int count = 0, width = 0;
    for (int i = 0; i < (int)layers.size; ++i) {
        const Workspace::Step &s = g.steps[i];
        bool shown = s.digit <= 8;
        Layer &l = layers[i];
        if (clicks) {
            l.active = shown ? s.hidden - s.digit >= 2 : !s.mine && (!s.fixedNear || s.hidden - s.fixedNear >= 2);
            if (shown ? !l.active : s.mine && s.paid) continue;
        } else {
            if (s.mine || (shown && s.digit && s.covered)) continue;
            l.active = shown ? !s.digit : !s.fixedNear;
        }
        l.rank = count++;
    }
    auto future = [&]<class Visit>(int i, Visit visit) {
        for (int j : g.topology.adjacent(g.steps[i].cell)) {
            int k = g.rank[j];
            if (k > i && layers[k].rank >= 0) visit(k, layers[k].rank - layers[i].rank - 1);
        }
    };
    for (int i = 0; i < (int)layers.size; ++i)
        if (layers[i].rank >= 0) future(i, [&](int, int offset) { width = std::max(width, offset + 1); });
    int words = geometry.words = (width + 63) / 64;
    vector<unsigned long long> &masks = geometry.masks;
    if (!masks.resize((mss::size_t)count * 3 * words, memoryLeft)) return false;
    std::fill_n(masks.data, masks.size, 0);
    vector<char> &shown = geometry.shown;
    if (clicks && !shown.resize(count, memoryLeft)) return false;
    for (int i = 0; i < (int)layers.size; ++i) {
        Layer &l = layers[i];
        if (l.rank < 0) continue;
        if (clicks) shown[l.rank] = g.steps[i].digit <= 8;
        l.offset = (mss::size_t)l.rank * 3 * words;
        future(i, [&](int k, int offset) {
            unsigned long long bit = 1ULL << (offset % 64);
            masks[l.offset + offset / 64] |= bit;
            if (layers[k].active) masks[l.offset + words + offset / 64] |= bit;
        });
    }
    if (clicks)
        for (int i = 0; i < count; ++i)
            for (int k = 0; k < width && i + 1 + k < count; ++k)
                if (shown[i + 1 + k]) masks[((mss::size_t)i * 3 + 2) * words + k / 64] |= 1ULL << (k % 64);
    if (!geometry.terms.data.resize(words, memoryLeft)) return false;
    std::fill_n(geometry.terms.data.data, words, 0);
    return geometry.states.push_back({0, words}, memoryLeft);
}

template <class Frontier, class Cell, class Layer, class Transition>
bool JointFilter::next(Frontier &geometry, unsigned state, Cell cell, const Layer &layer, Transition &result,
                       std::uint64_t &memoryLeft) {
    using Cache = Workspace::FrontierStep::Cache;
    vector<Cache> &transitions = geometry.transitions;
    int epoch = layer.rank + 1;
    if (state >= transitions.size) {
        mss::size_t first = transitions.size;
        if (!transitions.resize(geometry.states.size, memoryLeft)) return false;
        for (; first < transitions.size; ++first)
            transitions[first].epoch = 0;
    }
    Cache &cache = transitions[state];
    if (cache.epoch != epoch) {
        // 同一前沿的转移只依赖三张投影位图。几何相同的扫描层共用结果。
        const unsigned long long *masks = geometry.masks.data;
        const mss::size_t stride = 3 * geometry.words;
        if (!cache.epoch || (stride && !std::equal(masks + layer.offset, masks + layer.offset + stride,
                                                   masks + (cache.epoch - 1) * stride)))
            for (Transition &t : cache.edges) t.cost = -1;
        cache.epoch = epoch;
    }
    Transition &t = cache.edges[(int)cell];
    if (t.cost < 0 && !compute(geometry, state, cell, layer, t, memoryLeft)) return false;
    result = t;
    return true;
}
// 行首为免费可达位图，其后每项由类型和接触位图组成。
// 直接在池尾生成下一行，重复状态只回退尾指针。
template <class Frontier, class Cell, class Layer, class Transition>
bool JointFilter::compute(Frontier &geometry, unsigned id, Cell cell, const Layer &l, Transition &result,
                          std::uint64_t &memoryLeft) {
    const bool active = cell == Cell::Active || cell == Cell::RevealedCenter;
    if (!geometry.words) {
        result = {0, cell == Cell::Number || cell == Cell::Active};
        return true;
    }
    vectorPool<unsigned long long> &terms = geometry.terms;
    vector<vectorPool<unsigned long long>::vector> &states = geometry.states;
    const vectorPool<unsigned long long>::vector row = states[id];
    vectorPool<unsigned long long>::vector part = terms.push_back();
    auto advance = [&]<class Width>(Width words) {
        const int stride = words + 1;
        const int n = (row.count - words) / stride;
        // 在尾部预留一张临时位图，合并接触当前格的分量。
        if (!terms.data.resize(part.offset + row.count + stride + words, memoryLeft)) return false;
        const unsigned long long *old = terms.data.data + row.offset;
        unsigned long long *reachable = terms.data.data + part.offset, *out = reachable + words;
        unsigned long long *connect = out + row.count + 1;
        const unsigned long long *contacts = geometry.masks.data + l.offset;
        const unsigned long long *revealed = contacts + 2 * words;
        std::copy_n(active ? contacts : contacts + words, words, connect);
        auto shift = [&](const unsigned long long *from, unsigned long long *to) {
            for (int w = 0; w < words; ++w)
                to[w] = (from[w] >> 1) | (w + 1 < words ? from[w + 1] << 63 : 0);
        };
        auto any = [&](const unsigned long long *p) {
            for (int w = 0; w < words; ++w)
                if (p[w]) return true;
            return false;
        };
        auto merge = [&](unsigned long long *a, const unsigned long long *b) {
            for (int w = 0; w < words; ++w)
                a[w] |= b[w];
        };
        bool reached = old[0] & 1, touched = reached;
        shift(old, reachable);
        int cost = 0, count = 0;
        for (int i = 0; i < n; ++i) {
            const unsigned long long *term = old + words + i * stride;
            bool meets = term[1] & 1;
            if (!term[0] && meets) touched = true;
            unsigned long long *dst = out + count * stride;
            shift(term + 1, dst + 1);
            if (active && meets) {
                if (!term[0]) merge(connect, dst + 1);
                if (term[0] == (unsigned)Cell::Mine) ++cost;
            } else if (any(dst + 1)) {
                dst[0] = term[0];
                ++count;
            } else if (term[0] != (unsigned)Cell::Mine)
                ++cost;
        }
        if (active && (reached || cell == Cell::RevealedCenter))
            merge(reachable, connect);
        else if (cell == Cell::Mine && touched)
            ++cost;
        else if (active || (cell == Cell::Number && !touched) || cell == Cell::Mine) {
            if (any(connect)) {
                unsigned long long *dst = out + count++ * stride;
                dst[0] = active ? 0 : (unsigned)cell;
                std::copy_n(connect, words, dst + 1);
            } else if (cell != Cell::Mine)
                ++cost;
        }
        // 接触集合被覆盖的分量只需记一次未激活费用。相同集合保留最早一项。
        for (int w = 0; w < words; ++w) {
            connect[w] = reachable[w] | revealed[w];
            reachable[w] &= ~revealed[w];
        }
        auto subset = [&](const unsigned long long *x, const unsigned long long *y) {
            for (int w = 0; w < words; ++w)
                if (x[w] & ~y[w]) return false;
            return true;
        };
        for (int i = 0; i < count; ++i) {
            unsigned long long *x = out + i * stride;
            if (x[0]) continue;
            if (subset(x + 1, connect)) {
                x[0] = (unsigned)Cell::Number;
                continue;
            }
            for (int j = 0; j < count; ++j) {
                const unsigned long long *y = out + j * stride;
                if (i == j || y[0] || !subset(x + 1, y + 1)) continue;
                if (i < j && std::equal(x + 1, x + stride, y + 1)) continue;
                x[0] = (unsigned)Cell::Number;
                break;
            }
        }
        // 同一接触集合上的单开与插旗互补，恰付一击。
        int kept = 0;
        for (int i = 0; i < count; ++i) {
            unsigned long long *x = out + i * stride;
            if (x[0]) {
                bool paired = false;
                for (int j = 0; j < kept; ++j) {
                    unsigned long long *y = out + j * stride;
                    if (!y[0] || y[0] == x[0] || !std::equal(x + 1, x + stride, y + 1)) continue;
                    paired = true;
                    --kept;
                    if (j != kept) std::copy_n(out + kept * stride, stride, y);
                    ++cost;
                    break;
                }
                if (paired) continue;
            }
            if (i != kept) std::copy_n(x, stride, out + kept * stride);
            ++kept;
        }
        if (!kept && !any(reachable)) {
            terms.pop_back(part);
            result = {0, cost};
            return true;
        }
        // 按类型及各字排序，使等价前沿具有相同的内容摘要。
        for (int i = 1; i < kept; ++i) {
            for (unsigned long long *x = out + i * stride; x > out; x -= stride) {
                if (!std::lexicographical_compare(x, x + stride, x - stride, x)) break;
                std::swap_ranges(x, x + stride, x - stride);
            }
        }
        part.count = words + kept * stride;
        vector<unsigned> &index = geometry.index;
        if (index.size < 2 * states.size) {
            if (!index.resize(std::max<mss::size_t>(64, 2 * index.size), memoryLeft)) return false;
            std::fill_n(index.data, index.size, 0);
            for (mss::size_t i = 1; i < states.size; ++i) {
                const vectorPool<unsigned long long>::vector key = states[i];
                mss::size_t at = geometry.hash(terms.data.data + key.offset, key.count) & (index.size - 1);
                while (index[at]) at = (at + 1) & (index.size - 1);
                index[at] = i;
            }
        }
        mss::size_t at = geometry.hash(reachable, part.count) & (index.size - 1);
        while (unsigned known = index[at]) {
            const vectorPool<unsigned long long>::vector key = states[known];
            if (part.count == key.count && std::equal(reachable, reachable + part.count, terms.data.data + key.offset)) {
                terms.pop_back(part);
                result = {known, cost};
                return true;
            }
            at = (at + 1) & (index.size - 1);
        }
        if (states.size > std::numeric_limits<unsigned>::max()) return false;
        result = {index[at] = (unsigned)states.size, cost};
        terms.data.size = part.offset + part.count;
        return states.push_back(part, memoryLeft);
    };
    if (geometry.words == 1) return advance(std::integral_constant<int, 1>{});
    return advance(geometry.words);
}

template <class Graph>
void JointFilter::carry(const Graph &g, unsigned long long *p, int at) {
    const Workspace::Step &s = g.steps[at];
    for (mss::size_t i = s.expireBegin; i < s.expireEnd; ++i)
        p[g.expires[i] / 64] &= ~(1ULL << (g.expires[i] % 64));
    for (mss::size_t i = s.groupBegin; i < s.groupEnd; ++i) {
        mss::size_t first = i, count = 0;
        while (g.groups[i] >= 0) {
            int j = g.groups[i++];
            count += (p[j / 64] >> (j % 64)) & 1;
        }
        for (mss::size_t k = first; k < i; ++k) {
            int j = g.groups[k];
            unsigned long long mask = 1ULL << (j % 64);
            if (k - first < count)
                p[j / 64] |= mask;
            else
                p[j / 64] &= ~mask;
        }
    }
}

template <class Step>
int JointFilter::digit(const Step &s, const unsigned long long *p) {
    if (s.mine || (s.own >= 0 && ((p[s.own / 64] >> (s.own % 64)) & 1))) return -1;
    if (s.digit <= 8) return s.digit;
    int n = s.fixedNear;
    for (int j = 0; j < s.count; ++j) {
        int k = s.neighbors[j];
        n += (p[k / 64] >> (k % 64)) & 1;
    }
    return n;
}

template <bool Cancellable, class Graph, class Walk, class Frontier, class Diagram>
bool JointFilter::measure(Cancellation *task, const Graph &g, Walk &walk, Frontier &geometry, Diagram &bv, std::uint64_t &memoryLeft) {
    using Edge = Workspace::Edge;
    using Cell = Workspace::Cell;
    using Frame = typename Walk::Frame;
    vector<Frame> &stack = walk.stack;
    vector<unsigned long long> &bits = walk.bits;
    int words = (g.width + 63) / 64;
    mss::size_t length = g.steps.size + g.variables.size;
    unsigned long long bytes = g.steps.size * sizeof(walk.memo[0]);
    if (bytes > memoryLeft) return false;
    memoryLeft -= bytes;
    walk.memo.resize(g.steps.size);
    if (!stack.resize(length + 1, memoryLeft) || !bits.resize((length + 1) * words, memoryLeft) || !bv.reset(memoryLeft)) return false;
    mss::size_t depth = 0;
    stack[0] = {g.root, 0, nullptr, {}, 0, 0, 0, 0};
    std::fill_n(bits.data, words, 0);
    Edge result{};
    unsigned visits = 0;
    while (depth >= 0) {
        if constexpr (Cancellable)
            if (!(++visits & 2047) && !task->running()) return false;
        // 危险：下行只写输入和阶段。第一支返回后才写 safe，结算格子时才写 cost。
        Frame &f = stack[depth];
        unsigned legal = f.legal, frontier = f.frontier;
        const unsigned long long *p = words ? bits.data + depth * words : nullptr;
        int at = f.at, v = f.v;
        auto descend = [&](int next, int variable, unsigned childLegal, unsigned state) {
            Frame &child = stack[++depth];
            child.legal = childLegal;
            child.frontier = state;
            child.at = next;
            child.v = variable;
            child.phase = 0;
            unsigned long long *dst = words ? bits.data + depth * words : nullptr;
            if (words) std::copy_n(p, words, dst);
            return dst;
        };
        if (!legal || at == (int)g.steps.size) {
            result = {legal ? 1U : 0U, 0};
            --depth;
            continue;
        }
        const Workspace::Step &s = g.steps[at];
        if (!f.phase) {
            // 同格内逐个引入雷位时，新增位仍在前沿，分支尚未汇合。只在跨格投影后查重。
            f.slot = nullptr;
            if (at && v == g.steps[at - 1].end) {
                f.slot = walk.memo[at].getOrInsert(Workspace::LayoutHash().key(legal, frontier, p, words), memoryLeft);
                if (!f.slot) return false;
                if (f.slot->node) {
                    result = *f.slot;
                    --depth;
                    continue;
                }
            }
            if (v < s.end) {
                f.phase = 1;
                descend(at, v + 1, g.nodes[legal].next[0], frontier);
            } else {
                Workspace::Transition t{frontier, 0};
                const Workspace::FrontierStep::Layer &l = geometry.layers[at];
                if (l.rank >= 0) {
                    int d = digit(s, p);
                    if (!next(geometry, frontier, d < 0 ? Cell::Passive : d ? Cell::Number : Cell::Active, l, t, memoryLeft))
                        return false;
                }
                f.phase = 3;
                f.cost = t.cost;
                unsigned long long *projected = descend(at + 1, v, legal, t.state);
                if (at + 1 < (int)g.steps.size) carry(g, projected, at + 1);
            }
            continue;
        }
        if (f.phase == 1) {
            // 不为非法布雷分支复制多字切片。
            if (!g.nodes[legal].next[1]) {
                if (!choice(bv, v, result, Edge{}, result, memoryLeft)) return false;
                if (f.slot) *f.slot = result;
                --depth;
                continue;
            }
            f.safe = result;
            f.phase = 2;
            unsigned long long *mine = descend(at, v + 1, g.nodes[legal].next[1], frontier);
            int slot = g.variables[v].slot;
            mine[slot / 64] |= 1ULL << (slot % 64);
            continue;
        }
        if (f.phase == 2) {
            if (!choice(bv, v, f.safe, result, result, memoryLeft)) return false;
        } else
            result.value += f.cost;
        if (f.slot) *f.slot = result;
        --depth;
    }
    bv.root = result;
    bv.root.value += g.knownBV;
    return true;
}

template <class Money, bool Cancellable, class Graph, class Diagram, class Links, class History>
bool JointFilter::solve(Cancellation *task, const Graph &g, const Diagram &bv, Diagram &output, Links &links, History &storage, int spent, Ratio minThrP,
                        std::uint64_t &memoryLeft) {
    using Action = Workspace::Action;
    using Layout = typename Links::Layout;
    using Move = Workspace::Move;
    using Group = Workspace::Group;
    using Edge = Workspace::Edge;
    using Cell = Workspace::Cell;
    using Transition = Workspace::Transition;
    using Level = Workspace::Level<Money>;
    using Answers = Workspace::Answers<Money>;
    using Visit = Workspace::Visit<Money>;
    using Range = Workspace::Range;
    using DiagramWeights = Workspace::DecisionDiagram::Weights;
    Workspace::Clicks &clicks = getWorkspace().clicks;
    Workspace::FrontierStep &geometry = getWorkspace().geometry;
    vector<Action> &scan = clicks.scan;
    vector<mss::size_t>(&index)[2] = clicks.index;
    std::deque<Level> &history = storage.layers;
    vector<Visit> &pending = storage.pending;
    Answers(&answers)[2] = storage.answers;
    const DiagramWeights weights{minThrP.denominator, minThrP.numerator};
    // 实验选取 120% 作为性能分界。门槛较低时在根节点统一筛选，避免反复筛选共享子图；
    // 门槛较高时在回溯途中提前剔除不达标的雷图，减少后续合并量。
    const bool filterAtRoot = minThrP <= Ratio(120, 100);
    if (!output.reset(memoryLeft) || !project(g, true, geometry, memoryLeft)) return false;
    int v = 0;
    for (int i = 0; i < (int)g.steps.size; ++i) {
        bool settle = geometry.layers[i].rank >= 0;
        int end = g.steps[i].end;
        if (v == end && settle && !scan.push_back({i, i, -1, true}, memoryLeft)) return false;
        for (; v < end; ++v)
            if (!scan.push_back({i, i, v, settle && v + 1 == end}, memoryLeft)) return false;
    }
    for (int i = 1; i < scan.size; ++i)
        scan[i - 1].through = scan[i].at;

    int words = (g.width + 63) / 64;
    auto prepare = [&](int parity, const Action &action, vector<Group> &groups) {
        vector<unsigned long long> &bits = links.pools[parity ^ 1];
        const vector<unsigned long long> &previous = links.pools[parity];
        const vector<Layout> &before = links.layouts[parity];
        vector<Layout> &after = links.layouts[parity ^ 1];
        vector<mss::size_t> &sources = links.sources;
        vector<Workspace::Source> &origins = links.origins;
        bits.clear();
        after.clear();
        sources.clear();
        // 每个前驱至多两个后继。按层一次分配索引，直接用后继行校验冲突。
        const std::uint64_t slots = std::bit_ceil((std::uint64_t)before.size << (1 + (action.variable >= 0)));
        if (!links.ids.resize(slots, memoryLeft)) return false;
        std::fill_n(links.ids.data, slots, 0);
        if (!origins.resize(before.size, memoryLeft)) return false;
        const Workspace::Step &s = g.steps[action.at];
        for (mss::size_t i = 0; i < before.size; ++i) {
            if constexpr (Cancellable)
                if (!(i & 1023) && !task->running()) return false;
            Group &group = groups[i];
            if (group.begin == group.end) continue;
            for (int bit = 0; bit < 1 + (action.variable >= 0); ++bit) {
                Move &move = group.moves[bit];
                Layout next = before[i];

                if (action.variable >= 0) {
                    next.legal = g.nodes[next.legal].next[bit];
                    if (!next.legal) continue;
                    Edge branch = Edge{next.frontier, 0}.branch(bv.nodes, action.variable, bit);
                    next.frontier = branch.node;
                    move.gain = branch.value;
                }
                mss::size_t mark = bits.size;
                if (!bits.resize(mark + words, memoryLeft)) return false;
                unsigned long long *mines = words ? bits.data + mark : nullptr;
                if (words) std::copy_n(previous.data + i * words, words, mines);
                if (bit) {
                    int slot = g.variables[action.variable].slot;
                    mines[slot / 64] |= 1ULL << (slot % 64);
                }
                move.future = bv.nodes[next.frontier].maximum;
                if (action.resolve) {
                    int d = digit(s, mines);
                    if (d < 0)
                        move.skip = s.paid ? Cell::Passive : Cell::Mine;
                    else {
                        move.skip = s.digit <= 8 ? Cell::Passive : d ? Cell::Number : Cell::Active;
                        if ((s.digit <= 8 || d) && s.hidden - d >= 2) move.take = s.digit <= 8 ? Cell::RevealedCenter : Cell::Active;
                    }
                }
                for (int j = action.at + 1; j <= action.through; ++j)
                    carry(g, mines, j);
                Workspace::LayoutHash hash;
                mss::size_t slot = hash(hash.key(next.legal, next.frontier, mines, words)) & (slots - 1);
                while (mss::size_t id = links.ids[slot]) {
                    const Layout &row = after[id - 1];
                    if (row.legal == next.legal && row.frontier == next.frontier &&
                        (!words || std::equal(mines, mines + words, bits.data + (id - 1) * words))) break;
                    slot = (slot + 1) & (slots - 1);
                }
                mss::size_t &id = links.ids[slot];
                if (!id) {
                    id = after.size + 1;
                    if (!after.push_back(next, memoryLeft) || !sources.push_back(0, memoryLeft)) return false;
                } else
                    bits.size = mark;
                move.destination = id;
                mss::size_t &head = sources[id - 1];
                origins[i].previous[bit] = head;
                head = 2 * i + bit + 1;
            }
        }
        return true;
    };
    // 同层重复查询同一状态时直接读取已算好的边，跨层复用仍由 next 核对投影。
    auto edge = [&](unsigned state, Cell cell, const Workspace::FrontierStep::Layer &layer, Transition &result) {
        if (state < geometry.transitions.size) {
            const Workspace::FrontierStep::Cache &cache = geometry.transitions[state];
            if (cache.epoch == layer.rank + 1 && cache.edges[(int)cell].cost >= 0) {
                result = cache.edges[(int)cell];
                return true;
            }
        }
        return next(geometry, state, cell, layer, result, memoryLeft);
    };
    auto choices = [&](const Action &action, const Move &move, unsigned state, long long balance, Transition(&out)[2], int &n) {
        n = 0;
        const Workspace::FrontierStep::Layer &layer = geometry.layers[action.at];
        long long available = balance + weights.bv * move.future;
        if (available < 0) return true;
        if (!action.resolve) {
            out[n++] = {state, 0};
            return true;
        }
        Transition skip;
        if (!edge(state, move.skip, layer, skip)) return false;

        if (weights.click * skip.cost <= available) out[n++] = skip;
        if (move.take != Cell::Passive && available >= weights.click) {
            Transition take;
            if (!edge(state, move.take, layer, take)) return false;
            ++take.cost;
            if (weights.click * take.cost <= available) {
                if (n && skip.state == take.state)
                    out[0].cost = std::min(skip.cost, take.cost);
                else
                    out[n++] = take;
            }
        }
        return true;
    };

    auto forward = [&](const Action &action, const Level &from, Level &to, int parity) {
        const vector<Layout> &layouts = links.layouts[parity ^ 1];
        vector<mss::size_t> &slots = index[0];

        pending.clear();
        if (!to.groups.resize(layouts.size, memoryLeft)) return false;
        std::fill_n(slots.data, slots.size, 0);
        for (mss::size_t i = 0; i < layouts.size; ++i) {
            if constexpr (Cancellable)
                if (!(i & 1023) && !task->running()) return false;
            mss::size_t begin = pending.size;
            for (mss::size_t link = links.sources[i]; link;) {
                mss::size_t source = (link - 1) / 2;
                int bit = (link - 1) & 1;
                const Group &group = from.groups[source];
                const Move &move = group.moves[bit];
                link = links.origins[source].previous[bit];
                for (mss::size_t at = group.begin; at < group.end; ++at) {
                    const Visit visit = from.at(at);
                    long long balance = visit.balance + weights.bv * move.gain;
                    Transition next[2];
                    int n;
                    if (!choices(action, move, visit.state, balance, next, n)) return false;
                    for (int j = 0; j < n; ++j) {
                        unsigned id = next[j].state;
                        if (id >= slots.size) {
                            mss::size_t old = slots.size;
                            if (!slots.resize(geometry.states.size, memoryLeft)) return false;
                            std::fill(slots.data + old, slots.data + slots.size, 0);
                        }
                        Money remain = (Money)(balance - weights.click * next[j].cost);
                        mss::size_t &slot = slots[id];
                        if (slot <= begin) {
                            if (!pending.push_back({id, remain}, memoryLeft)) return false;
                            slot = pending.size;
                        } else
                            pending[slot - 1].balance = std::max(pending[slot - 1].balance, remain);
                    }
                }
            }
            to.groups[i] = {begin, pending.size, layouts[i].frontier, {}};
        }
        // 正余额不超过全盘 3BV 权重，负余额由尚能取得的 3BV 抵偿。两列都放得下才压缩。
        const long long bound = weights.bv * (bv.root.value + bv.nodes[bv.root.node].maximum);
        if (bound <= 127 && geometry.states.size <= (1u << 24)) {
            if (!to.packed.resize(pending.size, memoryLeft)) return false;
            for (mss::size_t i = 0; i < pending.size; ++i)
                to.packed[i] = pending[i].state | ((std::uint32_t)(pending[i].balance + 128) << 24);
            return true;
        }
        if (!to.visits.resize(pending.size, memoryLeft)) return false;
        std::copy_n(pending.data, pending.size, to.visits.data);
        return true;
    };
    // 按后继组查找可达前沿，拒绝属于同一状态但落在其他组区间的旧下标。
    auto restore = [&](const Action &action, const Level &from, const Answers &tails, Answers &heads) {
        const int branches = 1 + (action.variable >= 0);
        for (int bit = 0; bit < branches; ++bit) {
            if (!index[bit].resize(geometry.states.size, memoryLeft)) return false;
            std::fill_n(index[bit].data, index[bit].size, 0);
        }
        heads.answers.size = 0;
        if (!heads.ranges.resize(from.groups.size, memoryLeft)) return false;
        mss::size_t indexed[2]{};
        for (mss::size_t id = 0; id < (mss::size_t)from.groups.size; ++id) {
            if constexpr (Cancellable)
                if (!(id & 1023) && !task->running()) return false;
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
                for (mss::size_t i = range.begin; i < range.end; ++i)
                    index[bit][tails.answers[i].visit.state] = i + 1;
            }
            const mss::size_t begin = heads.answers.size;
            if (ranges[0] || ranges[1]) {
                for (mss::size_t at = group.begin; at < group.end; ++at) {
                    const Visit visit = from.at(at);
                    Edge edges[2]{};
                    for (int bit = 0; bit < branches; ++bit) {
                        if (!ranges[bit]) continue;
                        const Range &target = tails.ranges[ranges[bit] - 1];
                        const Move &move = group.moves[bit];
                        long long balance = visit.balance + weights.bv * move.gain;
                        Transition next[2];
                        int n;
                        if (!choices(action, move, visit.state, balance, next, n)) return false;
                        for (int i = 0; i < n; ++i) {
                            const mss::size_t slot = index[bit][next[i].state];
                            if (slot <= target.begin || slot > target.end) continue;
                            const Workspace::Answer<Money> &answer = tails.answers[slot - 1];
                            Edge edge = answer.clicks;
                            long long remainingBalance = balance - weights.click * next[i].cost;
                            // 正推只保留最大余额。若不在根节点统一筛选，余额更小的前驱须重新筛选衔接的雷图。
                            if (!filterAtRoot && remainingBalance < answer.visit.balance) {
                                const Workspace::DecisionDiagram::Node &tail = output.nodes[edge.node];
                                const Workspace::DecisionDiagram::Node &value = bv.nodes[target.bv];
                                if (remainingBalance + weights.bv * value.maximum < weights.click * (edge.value + tail.minimum))
                                    continue;
                                if (remainingBalance + weights.bv * value.minimum < weights.click * (edge.value + tail.maximum) &&
                                    !apply<true, Cancellable>(task, output, edge, Edge{target.bv, 0}, bv, remainingBalance, weights, edge, memoryLeft))
                                    return false;
                            }
                            if (edge.node) {
                                edge.value += next[i].cost;
                                Edge &best = edges[bit];
                                if (!best.node)
                                    best = edge;
                                else if (best.node == edge.node)
                                    best.value = std::min(best.value, edge.value);
                                else if (!apply<false, Cancellable>(task, output, best, edge, output, 0, weights, best, memoryLeft))
                                    return false;
                            }
                        }
                    }
                    Edge edge = edges[0];
                    if (action.variable >= 0 && edges[0] != edges[1] &&
                        !choice(output, action.variable, edges[0], edges[1], edge, memoryLeft))
                        return false;
                    if ((edge.node && !heads.answers.push_back({visit, edge}, memoryLeft))) return false;
                }
            }
            const mss::size_t end = heads.answers.size;
            heads.ranges[id] = {begin, end, group.bv};
        }

        return true;
    };
    int count = scan.size;
    unsigned long long bytes = (scan.size + 1) * sizeof(Level);
    if (bytes > memoryLeft) return false;
    memoryLeft -= bytes;
    history.resize(scan.size + 1);
    Level &start = history[0];
    if (!links.pools[0].resize(words, memoryLeft)) return false;
    std::fill_n(links.pools[0].data, words, 0);
    Money balance = (Money)(weights.bv * bv.root.value - weights.click * spent);
    if (!links.layouts[0].push_back({g.root, bv.root.node}, memoryLeft) ||
        !start.groups.push_back({0, 1, bv.root.node, {}}, memoryLeft) || !start.visits.push_back({0, balance}, memoryLeft))
        return false;

    for (int i = 0; i < count; ++i) {
        const Action &a = scan[i];
        Level &from = history[i], &to = history[i + 1];
        if (!prepare(i & 1, a, from.groups)) return false;
        if (!forward(a, from, to, i & 1)) return false;
        if (!to.size()) {
            memoryLeft += pending.release();
            return true;
        }
    }
    memoryLeft += pending.release();
    links.release(memoryLeft);
    Level &last = history[count];
    Answers &terminal = answers[count & 1];
    if (!terminal.answers.resize(last.size(), memoryLeft) || !terminal.ranges.resize(last.groups.size, memoryLeft)) return false;
    for (mss::size_t i = 0; i < last.size(); ++i)
        terminal.answers[i] = {last.at(i), {1, 0}};
    for (mss::size_t i = 0; i < last.groups.size; ++i) {
        const Group &group = last.groups[i];
        terminal.ranges[i] = {group.begin, group.end, group.bv};
    }
    memoryLeft += last.release();
    for (int i = count - 1; i >= 0; --i) {
        const Action &a = scan[i];
        Level &from = history[i];
        Answers &heads = answers[i & 1], &tails = answers[(i + 1) & 1];
        if (!restore(a, from, tails, heads)) return false;
        memoryLeft += from.release();
        if (!heads.answers.size) return true;
    }
    output.root = answers[0].answers[0].clicks;
    if (filterAtRoot)
        return apply<true, Cancellable>(task, output, output.root, bv.root, bv, -weights.click * spent, weights, output.root, memoryLeft);
    return true;
}

template <bool Cancellable, class Graph, class Diagram>
bool JointFilter::collect(Cancellation *task, const Graph &g, const Diagram &bv, const Diagram &output, Result &result, std::uint64_t &memoryLeft) {
    using Frame = Workspace::Frame;
    using Edge = Workspace::Edge;
    vector<Frame> &stack = getWorkspace().path;
    vector<int> &mines = getWorkspace().mines;
    const vector<Workspace::DecisionDiagram::Node> &nodes = output.nodes;
    if (!stack.resize(g.variables.size + 1, memoryLeft) || !mines.resize(g.fixed.size, memoryLeft)) return false;
    std::copy_n(g.fixed.data, g.fixed.size, mines.data);
    // 只保存仍需访问的有雷分支。沿唯一可行分支直接前进，回溯时一次恢复雷位前缀。
    Frame current{g.root, bv.root, output.root, 0, 0};
    int pending = 0;
    unsigned visits = 0;
    for (;;) {
        if constexpr (Cancellable)
            if (!(++visits & 2047) && !task->running()) return false;
        const int i = current.at;
        if (i == (int)g.variables.size) {
            vectorPool<int>::vector part = result.mines.push_back();
            part.count = mines.size;
            if (!result.mines.data.resize(part.offset + part.count, memoryLeft) ||
                !result.layouts.push_back({part, current.value.value, current.clicks.value}, memoryLeft))
                return false;
            if (part.count) std::copy_n(mines.data, mines.size, result.mines.data.data + part.offset);
        } else {
            const unsigned *next = g.nodes[current.legal].next;
            if (next[1]) {
                const Edge mine = current.clicks.branch(nodes, i, 1);
                if (mine.node)
                    stack[pending++] = {next[1], current.value.branch(bv.nodes, i, 1), mine, i + 1, (int)mines.size};
            }
            if (next[0]) {
                const Edge safe = current.clicks.branch(nodes, i, 0);
                if (safe.node) {
                    current = {next[0], current.value.branch(bv.nodes, i, 0), safe, i + 1, 0};
                    continue;
                }
            }
        }
        if (!pending) break;
        current = stack[--pending];
        mines.size = current.mineCount;
        if (!mines.push_back(g.variables[current.at - 1].cell, memoryLeft)) return false;
    }
    return true;
}

// 两种输入共用合法雷图和扫描计划。输出为按相同变量顺序查询的 3BV 图和总击数图。
template <bool Cancellable, class Graph, class Diagram>
bool JointFilter::evaluate(Cancellation *task, const Graph &g, int spent, Ratio minThrP, Diagram &bv, Diagram &output,
                           std::uint64_t &memoryLeft) {
    output.root = {};
    if (!g.root) return true;
    Workspace::Walk &walk = getWorkspace().walk;
    Workspace::Links &links = getWorkspace().links;
    Workspace::FrontierStep &geometry = getWorkspace().geometry;
    bool ok = project(g, false, geometry, memoryLeft) && measure<Cancellable>(task, g, walk, geometry, bv, memoryLeft);
    walk.release(memoryLeft);
    geometry.release(memoryLeft);
    bv.tables.release(memoryLeft);
    if (!ok) return false;
    int maximum = bv.root.value + bv.nodes[bv.root.node].maximum;
    if (minThrP.numerator && Scoring().budget(maximum, minThrP) < spent) return true;
    // 正余额至多为全盘 3BV 的权重。每格至多贡献一次激活和一次结算，负端还要计入已花击数。
    const long long maxClicks = spent + 2LL * g.steps.size;
    if (1LL * maximum * minThrP.denominator <= std::numeric_limits<int>::max() &&
        (!minThrP.numerator || maxClicks <= -(long long)std::numeric_limits<int>::min() / minThrP.numerator)) {
        Workspace::History<int> &history = getWorkspace().compact;
        ok = solve<int, Cancellable>(task, g, bv, output, links, history, spent, minThrP, memoryLeft);
        history.release(memoryLeft);
    } else {
        Workspace::History<long long> &history = getWorkspace().large;
        ok = solve<long long, Cancellable>(task, g, bv, output, links, history, spent, minThrP, memoryLeft);
        history.release(memoryLeft);
    }
    links.release(memoryLeft);
    geometry.release(memoryLeft);
    getWorkspace().clicks.release(memoryLeft);
    output.tables.release(memoryLeft);
    if (ok && output.root.node) output.root.value += spent;
    return ok;
}

MSS_NOINLINE JointFilter::Workspace &JointFilter::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

template <bool Cancellable, class Graph>
bool JointFilter::buildBatch(Cancellation *task, Graph &g, span<const std::uint64_t> words, int stride, int mines,
                             Ratio threshold, std::uint64_t &left) {
    Workspace::Ordering &ordering = getWorkspace().ordering;
    vector<int> &state = getWorkspace().state;
    const int cells = g.topology.rows() * g.topology.cols(), count = words.size / stride;
    if (!g.rank.resize(cells, left) || !state.resize(cells, left)) return false;
    using Cell = probability::ObservedBoard::CellState;
    for (int j = 0; j < stride; ++j) {
        std::uint64_t all = words[j], any = all;
        for (int i = 1; i < count; ++i) {
            if constexpr (Cancellable)
                if (!(i & 2047) && !task->running()) return false;
            all &= words[i * stride + j];
            any |= words[i * stride + j];
        }
        for (int k = 0; k < 64 && j * 64 + k < cells; ++k)
            state[j * 64 + k] = (int)((all >> k & 1) ? Cell::ForcedMine : (any >> k & 1) ? Cell::Hidden : Cell::ForcedSafe);
    }
    if (!order(g, ordering, state, mines, cells > mines, threshold, left)) return false;
    if (!g.steps.size && cells > mines) {
        g.root = 0;
        return true;
    }
    if (!g.nodes.resize(2, left)) return false;
    g.nodes[0] = g.nodes[1] = {};
    g.root = 1;
    const int depth = g.variables.size;
    if (depth) {
        Workspace::Placement &p = getWorkspace().placement;
        if (!p.active.resize(count, left) || !p.resize(depth, left)) return false;
        // 只对盘号分区。左支下行时保留右支区间，重复雷图在终点自然合并。
        int *ids = p.active.data;
        for (int i = 0; i < count; ++i) ids[i] = i;
        int d = 0, begin = 0, end = count;
        unsigned child = 0, visits = 0;
        for (;;) {
            if (begin != end && d < depth) {
                if constexpr (Cancellable) {
                    visits += end - begin;
                    if (visits >= 2048) {
                        if (!task->running()) return false;
                        visits = 0;
                    }
                }
                const int cell = g.variables[d].cell;
                const std::uint64_t *column = words.data + cell / 64;
                const std::uint64_t mask = 1ULL << (cell % 64);
                const int mid = std::partition(ids + begin, ids + end, [&](int i) { return !(column[i * stride] & mask); }) - ids;
                Workspace::Placement::Level &frame = p.levels[d++];
                frame.begin = mid;
                frame.end = end;
                frame.branch = 0;
                end = mid;
                continue;
            }
            child = begin != end;
            while (d) {
                Workspace::Placement::Level &frame = p.levels[d - 1];
                frame.node.next[frame.branch] = child;
                if (!frame.branch) {
                    frame.branch = 1;
                    begin = frame.begin;
                    end = frame.end;
                    break;
                }
                // 同层两条边都相同才共享后缀。保留完整的子节点对做相等判断。
                --d;
                const std::uint64_t key = ((unsigned long long)frame.node.next[1] << 32) | frame.node.next[0];
                unsigned *id = p.memo[d].getOrInsert({key, splitmix64(key)}, left);
                if (!id) return false;
                if (!*id) {
                    if (g.nodes.size > std::numeric_limits<unsigned>::max()) return false;
                    *id = g.nodes.size;
                    if (!g.nodes.push_back(frame.node, left)) return false;
                }
                child = *id;
            }
            if (!d) break;
        }
        g.root = child;
        p.release(left);
    }
    return schedule(g, ordering, state, nullptr, left);
}

JointFilter::Status JointFilter::filter(Position::State &position, Position::Pool &positions, Ratio minThrP,
                                        std::uint64_t jointMemoryBytes, Result &result) {
    result.layouts.release();
    result.mines.data.release();
    assert_(minThrP.denominator > 0 && minThrP.numerator >= 0, "联合筛选门槛须为有限非负数");
    Workspace::Graph &graph = getWorkspace().graph;
    Workspace::DecisionDiagram &bv = getWorkspace().bv, &output = getWorkspace().output;
    vector<int> &state = getWorkspace().state;
    std::uint64_t left = getWorkspace().begin(position.board.cells.rows(), position.board.cells.cols(), jointMemoryBytes);
    Cancellation::Check check;
    const bool ok = check.dispatch([&]<bool Cancellable>(Cancellation *task) {
        if constexpr (Cancellable)
            if (!task->running()) return false;
        const bool built = build<Cancellable>(task, graph, state, position, positions, minThrP, left);
        getWorkspace().releaseBuild(left);
        if (!built || !evaluate<Cancellable>(task, graph, position.clicks(), minThrP, bv, output, left)) return false;
        return !output.root.node || collect<Cancellable>(task, graph, bv, output, result, left);
    });
    const bool cancelled = check.cancelled();
    left += result.layouts.allocatedBytes() + result.mines.data.allocatedBytes();
    getWorkspace().finish(ok && !cancelled, jointMemoryBytes, left);
    if (ok && !cancelled) return Status::Ok;
    result.layouts.release();
    result.mines.data.release();
    return cancelled ? Status::Cancelled : Status::MemoryLimit;
}

JointFilter::Status JointFilter::filterBatch(int rows, int cols, span<const std::uint64_t> words, Ratio minThrP,
                                             std::uint64_t jointMemoryBytes, span<BatchResult> result) {
    assert_(minThrP.denominator > 0 && minThrP.numerator >= 0, "联合筛选门槛须为有限非负数");
    assert_(rows > 0 && cols > 0 && rows <= std::numeric_limits<int>::max() / cols, "批量筛选盘面尺寸无效");
    const int cells = rows * cols, stride = (cells - 1) / 64 + 1;
    assert_(result.size >= 0 && words.size == 1LL * stride * result.size, "雷图批长度与输出盘数不匹配");
    if (!result.size) return Status::Ok;
    assert_(words.data && result.data, "非空雷图批须提供输入和输出缓冲区");
    Workspace::Graph &graph = getWorkspace().graph;
    Workspace::DecisionDiagram &bv = getWorkspace().bv, &output = getWorkspace().output;
    std::uint64_t left = getWorkspace().begin(rows, cols, jointMemoryBytes);
    Cancellation::Check check;
    Status status = check.dispatch([&]<bool Cancellable>(Cancellation *task) {
        int mines = 0;
        for (int i = 0; i < result.size; ++i) {
            if constexpr (Cancellable)
                if (!(i & 1023) && !task->running()) return Status::Cancelled;
            const std::uint64_t *layout = words.data + i * stride;
            assert_(!(cells % 64) || !(layout[stride - 1] >> (cells % 64)), "雷图末字空位须为零");
            int count = 0;
            for (int j = 0; j < stride; ++j) count += std::popcount(layout[j]);
            assert_(!i || count == mines, "同批雷图的雷数须一致");
            mines = count;
            result[i].qualified = false;
        }
        const bool built = graph.topology.reset(rows, cols, left) &&
                           buildBatch<Cancellable>(task, graph, words, stride, mines, minThrP, left);
        getWorkspace().releaseBuild(left);
        if (!built || !evaluate<Cancellable>(task, graph, 0, minThrP, bv, output, left)) return Status::MemoryLimit;
        if (!output.root.node) return Status::Ok;
        for (int i = 0; i < result.size; ++i) {
            if constexpr (Cancellable)
                if (!(i & 1023) && !task->running()) return Status::Cancelled;
            Workspace::Edge value = bv.root, clicks = output.root;
            for (int j = 0; j < graph.variables.size && clicks.node; ++j) {
                const int cell = graph.variables[j].cell;
                const bool mine = (words[i * stride + cell / 64] >> (cell % 64)) & 1;
                clicks = clicks.branch(output.nodes, j, mine);
                value = value.branch(bv.nodes, j, mine);
            }
            if (clicks.node) result[i] = {value.value, clicks.value, true};
        }
        return Status::Ok;
    });
    if (check.cancelled()) status = Status::Cancelled;
    getWorkspace().finish(status == Status::Ok, jointMemoryBytes, left);
    return status;
}

} // 命名空间 mss::thrp
