#include "algo/thrp_engine/bruteforce/endgame_filter.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <memory>
#include <utility>
#include <variant>
#include <limits>

#include "algo/zini_engine/base/scoring.h"
#include "core/algorithm/neighbors.h"
#include "algo/zini_engine/dom/frontier_rule.h"
#include "algo/thrp_engine/bruteforce/bv_counter.h"
#include "core/compiler.h"
#include "core/assert.h"
#include "core/datastructure/flat_hashtable.h"
#include "core/datastructure/hash.h"

namespace mss::thrp {

struct EndgameFilter::Workspace {
    struct DecisionDiagram {
        struct Weights {
            long long bv, click;
        };

        struct Node;
        struct Edge {
            unsigned int node; // 决策图节点下标。0 无可行雷图，1 后缀取常数。
            int value;         // 一份雷位分配的结果等于沿路径累加的边权。
            bool operator==(const Edge &) const = default;
        };

        struct Node {
            Edge branches[2];
            int variable;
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
        struct Frame {
            Edge a, b, safe;
            long long balance;
            U128 key;
            int variable, offset;
            bool second;
        };
        struct Cached {
            U128 key;
            Edge value;
        };
        struct Tables {
            vector<Frame> stack;
            FlatHashTable<Key, unsigned int, KeyHash> index;
            // minima 按雷图取两个点击数函数的最小值，limits 按剩余预算筛选雷图。
            vector<Cached> minima, limits;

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
            nodes[0] = {{{0, 0}, {0, 0}}, std::numeric_limits<int>::max(), 0};
            nodes[1] = {{{1, 0}, {1, 0}}, std::numeric_limits<int>::max(), 0};
            return true;
        }
    };

    struct Graph {
        using Cell = probability::ObservedBoard::CellState;
        // first、last 是本雷位被读取的闭区间，slot 只在该区间占用。
        struct Variable {
            int cell, first, last, slot, lastFree;
        };
        // 危险：为免清零整张表，order 先写格号和覆盖标记，build 写 equation，schedule 补齐其余字段。邻位只读前 count 项。
        struct Step {
            int cell, end, digit, hidden, fixedNear, own, start, equation;
            bool mine, paid, covered;
            int neighbors[8], count;
            mss::size_t expireBegin, expireEnd, groupBegin, groupEnd;
        };
        // 每个变量只改变相邻数字的缺雷数。用同一份余额判定合法性及已揭中心的后续旗费。
        struct Rule {
            int index, capacity;
        };
        struct Placement {
            Rule rules[8];
            int count;
            bool reserved;
        };
        vector<Placement> effects;
        vector<unsigned char> needs;
        int remaining;
        Neighbors neighbors;
        vector<int> rank, fixed, expires, groups;
        vector<Variable> variables;
        vector<Step> steps;
        int width, knownBV;

        struct Ordering {
            // 危险：order 和 schedule 复用邻格数组，每步重新填前 count 项。只有 schedule 使用并重置 grouped。
            struct Uses {
                int ids[8], count;
                bool grouped;
            };
            struct Mark {
                bool keep, seen, covered;
            };
            vector<Mark> marks;
            vector<int> queue, cells, delta, live, slot;
            vector<Uses> uses;
            vector<Variable> vars;
            vector<int> state;
            bool hidden(int i) const {
                return state[i] == (int)Cell::Hidden || state[i] == (int)Cell::ForcedSafe;
            }
            std::uint64_t release() {
                return state.release() + marks.release() + queue.release() +
                       cells.release() + delta.release() + live.release() + slot.release() + uses.release() + vars.release();
            }
        } ordering;

        using Edge = DecisionDiagram::Edge;
        struct Frame {
            Edge value, clicks;
            int at, mineCount;
        };
        vector<Frame> stack;
    };

    struct Window {
        enum class Cell : unsigned char { Passive, Number, Mine, Active, RevealedCenter, HiddenCenter, Count };
        using Word = zini::FrontierRule::Word;
        struct Layer {
            mss::size_t offset;
            int rank;
            bool active;
            unsigned char paidSlots, pendingPaid;
            int slots[8], variables, fixed, adjacent, shown;
            Layer()
                : offset(0), rank(-1), active(false), paidSlots(0), pendingPaid(0), slots{},
                  variables(0), fixed(0), adjacent(0), shown(0) {}
        };
        struct Transition {
            unsigned state;
            int cost;
        };
        struct Choices {
            Transition first, second;
            zini::FrontierRule::Bound bound;
        };
        // 危险：扩容时只初始化 epoch；首次访问先写后继，才可登记为当前层。
        struct Cache {
            int epoch;
            Choices edges;
        };
        vector<char> shown;
        // 各层依次保存接触格、可激活格和已揭格，每张位图占 words 个字。
        vector<Word> masks;
        vector<Layer> layers;
        vector<Cache> transitions[(int)Cell::Count];
        vector<Word> data, scratch;
        int words;
        // 第一组含永久起点。各组之后依次存未决数字和旗的接触集合。
        enum : Word { anchor = 1ULL << 63 };
        struct State {
            mss::size_t offset;
            int groups, numbers, mines;
            unsigned previous;
            int size(int words) const { return (1 + groups + numbers + mines) * words; }
        };
        vector<State> states;
        FlatHashTable<Word, unsigned> index;

        bool intern(State part, int cost, Transition &edge, std::uint64_t &left) {
            const Word *key = data.data + part.offset;
            Word hash = part.groups;
            for (int i = words; i < part.size(words); ++i) hash = (hash ^ key[i]) * 0x9e3779b97f4a7c15ULL;
            unsigned *head = index.getOrInsert(hash ^ part.numbers, left);
            if (!head) return false;
            for (unsigned id = *head; id; id = states[id - 1].previous) {
                const State &other = states[id - 1];
                if (part.groups != other.groups || part.numbers != other.numbers || part.mines != other.mines) continue;
                if (!std::equal(key + words, key + part.size(words), data.data + other.offset + words)) continue;
                data.size = part.offset;
                edge = {id - 1, cost};
                return true;
            }
            if (states.size >= std::numeric_limits<unsigned>::max()) return false;
            edge = {(unsigned)states.size, cost};
            part.previous = std::exchange(*head, edge.state + 1);
            return states.push_back(part, left);
        }
    };

    // variable 为 -1 时只结算当前格，through 是进入下一步之前需要清退雷位的最后一层。
    struct Action {
        int at, through, variable;
        bool resolve;
    };
    // destination 为后继组号加一，零表示当前分支不可达。
    struct Move {
        mss::size_t destination;
        int gain, future;
        Window::Cell kind;
        unsigned char unpaid, safe;
        bool operator==(const Move &) const = default;
    };
    // [begin,end) 是本组的可达状态。入边只连一次，反向筛选按相同次序遍历。
    struct Group {
        mss::size_t begin, end;
        unsigned bv;
        Move moves[2];
        mss::size_t incoming, previous[2];
    };

    template <class Balance>
    struct Plan {
        using Money = Balance;
        struct Visit {
            unsigned state;
            Money balance;
        };
        struct Level {
            vector<Group> groups;
            vector<Visit> visits;
            unsigned long long release() { return groups.release() + visits.release(); }
        };
        Window geometry;
        vector<Action> scan;
        std::unique_ptr<Level[]> history;
    };

    // 相邻两层交替使用，布局 i 的雷位图从第 i * words 个字开始。
    struct Links {
        vector<unsigned long long> pools[2];
        struct Suffix {
            mss::size_t group;
            DecisionDiagram::Edge bv;
        };
        vector<Suffix> suffix[2];
        vector<mss::size_t> ids;
        void release(std::uint64_t &memoryLeft) {
            memoryLeft += ids.release() +
                          pools[0].release() + pools[1].release() + suffix[0].release() + suffix[1].release();
        }
    };

    struct Zeros {
        vector<BvCounter::Step> steps;
        vector<int> labels;
        int width;
    };

    Graph graph;
    DecisionDiagram bv, output;
    std::variant<std::monostate, Plan<int>, Plan<long long>> plan;
    Zeros zeros;
    Links links;
    vector<mss::size_t> index;
    vector<DecisionDiagram::Edge> answers[2];

    void releaseSearch() {
        plan.emplace<std::monostate>();
        index.release();
        answers[0].release();
        answers[1].release();
    }

    void clear() {
        std::destroy_at(this);
        std::construct_at(this);
    }
};

MSS_NOINLINE EndgameFilter::Workspace &EndgameFilter::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

// 已揭零区若仍接触未揭格，整块参加连通性计算。其余已完成的 3BV 直接计入根边权。
template <class Graph>
bool EndgameFilter::order(Graph &g, int mines, int minimum, zini::Ratio minThrP, std::uint64_t &memoryLeft) {
    using Cell = Workspace::Graph::Cell;
    using Ordering = Workspace::Graph::Ordering;
    using Variable = Workspace::Graph::Variable;
    Ordering &o = g.ordering;
    const vector<int> &state = o.state;
    const int n = (int)state.size, rows = g.neighbors.rows(), cols = g.neighbors.cols();
    vector<Ordering::Mark> &marks = o.marks;
    vector<int> &queue = o.queue, &cells = o.cells, &delta = o.delta;
    if (!marks.resize(n, memoryLeft) || !delta.resize(n + 1, memoryLeft)) return false;
    std::fill_n(marks.data, n, Ordering::Mark{});
    g.knownBV = 0;
    int maximum = n - mines;
    for (int i = 0; i < n; ++i) {
        if (state[i] == (int)Cell::ForcedMine)
            if (!g.fixed.push_back(i, memoryLeft)) return false;
        if (o.hidden(i)) {
            marks[i].keep = true;
            for (int j : g.neighbors.adjacent(i))
                marks[j].keep = true;
        }
    }
    for (int i = 0; i < n; ++i)
        if (!state[i] && !marks[i].seen) {
            queue.clear();
            if (!queue.push_back(i, memoryLeft)) return false;
            marks[i].seen = true;
            bool touches = false;
            ++maximum;
            for (int k = 0; k < queue.size; ++k) {
                touches |= marks[queue[k]].keep;
                marks[queue[k]].covered = true;
                for (int j : g.neighbors.adjacent(queue[k])) {
                    marks[j].covered = true;
                    if (!state[j] && !marks[j].seen) {
                        marks[j].seen = true;
                        if (!queue.push_back(j, memoryLeft)) return false;
                    }
                }
            }
            if (touches)
                for (int j = 0; j < queue.size; ++j)
                    marks[queue[j]].keep = true;
            else
                ++g.knownBV;
        }
    // 每个已揭零区至多贡献一个 3BV，边缘格不再单计。后续揭零只会降低这个上界。
    maximum -= std::count_if(marks.data, marks.data + n, [](Ordering::Mark m) { return m.covered; });
    if (!minThrP.reached(maximum, minimum)) {
        g.steps.clear();
        return true;
    }
    for (int i = 0; i < n; ++i)
        if (state[i] > 0 && state[i] <= 8) {
            if (!marks[i].keep)
                g.knownBV += !marks[i].covered;
            else {
                int count = 0;
                for (int j : g.neighbors.adjacent(i))
                    count += state[j] > 8;
                if (count - state[i] >= 2)
                    for (int j : g.neighbors.adjacent(i))
                        if (state[j] == (int)Cell::ForcedMine) marks[j].keep = true;
            }
        }
    for (int i = 0; i < n; ++i)
        if (marks[i].keep)
            if (!cells.push_back(i, memoryLeft)) return false;
    const int length = (int)cells.size;
    if (!g.steps.resize(length, memoryLeft)) return false;
    vector<Variable> &vars = o.vars;
    vector<Ordering::Uses> &neighbors = o.uses;
    if (!queue.resize(length + 1, memoryLeft) || !neighbors.resize(n, memoryLeft)) return false;
    vars.clear();
    for (int i = 0; i < length; ++i) {
        int c = cells[i];
        Ordering::Uses &near = neighbors[c];
        near.count = 0;
        for (int j : g.neighbors.adjacent(c))
            if (marks[j].keep && (o.hidden(c) || o.hidden(j))) near.ids[near.count++] = j;
        if (state[c] == (int)Cell::Hidden && !vars.push_back({c, -1, -1, -1, -1}, memoryLeft)) return false;
    }
    // 选序结束后，schedule 复用这两段空间分配雷位。
    vector<int> &row = o.live, &column = o.slot;
    if (!row.resize(length, memoryLeft) || !column.resize(length, memoryLeft)) return false;
    double best = std::numeric_limits<double>::infinity();
    auto consider = [&]() {
        // 雷位保留到最后一次读取，已扫格保留到最后一个相关邻格。按区间差分估计两种宽度。
        std::fill_n(delta.data, length + 1, 0);
        std::fill_n(queue.data, length + 1, 0);
        for (int i = 0; i < length; ++i) {
            int c = cells[i], end = g.rank[c];
            const Ordering::Uses &near = neighbors[c];
            for (int k = 0; k < near.count; ++k)
                end = std::max(end, g.rank[near.ids[k]]);
            ++queue[g.rank[c]];
            --queue[end];
        }
        for (mss::size_t i = 0; i < vars.size; ++i) {
            Variable &v = vars[i];
            v.first = v.last = g.rank[v.cell];
            const Ordering::Uses &near = neighbors[v.cell];
            for (int k = 0; k < near.count; ++k) {
                int j = near.ids[k];
                if (!o.hidden(j)) continue;
                v.first = std::min(v.first, g.rank[j]);
                v.last = std::max(v.last, g.rank[j]);
            }
            ++delta[v.first];
            --delta[v.last + 1];
        }
        int width = 0, live = 0, boundary = 0;
        double work = 0;
        for (int i = 0; i < length; ++i) {
            live += delta[i];
            boundary += queue[i];
            width = std::max(width, live);
            // 边界格同时影响覆盖和连通性。用四次方加重宽处的代价，越靠后需衔接的前驱越多。
            double load = live + 2.0 * boundary;
            double square = load * load;
            work += square * square * (length + (double)i);
            if (work >= best) return true;
        }
        best = work;
        g.width = width;
        for (int i = 0; i < length; ++i) {
            int c = cells[i];
            g.steps[g.rank[c]].cell = c;
            g.steps[g.rank[c]].covered = marks[c].covered;
        }
        if (!g.variables.resize(vars.size, memoryLeft)) return false;
        std::copy_n(vars.data, vars.size, g.variables.data);
        return true;
    };
    for (int d = 0; d < 8; ++d) {
        const int height = d & 4 ? cols : rows, width = d & 4 ? rows : cols;
        auto cell = [&](int r, int c) {
            int y = d & 4 ? c : r, x = d & 4 ? r : c;
            return (d & 1 ? rows - 1 - y : y) * cols + (d & 2 ? cols - 1 - x : x);
        };
        auto line = [&](int c) { return d & 4 ? c % cols : c / cols; };
        int count = 0;
        for (int r = 0; r < height; ++r)
            for (int c = 0; c < width; ++c) {
                int id = cell(r, c);
                if (marks[id].keep) row[count++] = id;
            }
        count = 0;
        for (int c = 0; c < width; ++c)
            for (int r = 0; r < height; ++r) {
                int id = cell(r, c);
                if (marks[id].keep) column[count++] = id;
            }
        // 前半按行、后半按列。只在有格子的行尝试转向。
        for (int cut = length; cut > 0;) {
            for (int i = 0; i < length; ++i)
                g.rank[row[i]] = i;
            int next = cut;
            for (int i = 0; i < length; ++i)
                if (g.rank[column[i]] >= cut) g.rank[column[i]] = next++;
            if (!consider()) return false;
            int r = line(row[cut - 1]);
            while (cut && line(row[cut - 1]) == r) --cut;
        }
        // 从一个格或一行格子出发，沿未揭区域逐层推进，避免同时穿过开口两侧。
        for (int edge = 0; edge < 2; ++edge) {
            for (int i = 0; i < length; ++i)
                g.rank[row[i]] = i;
            for (int i = 0; i < length; ++i) marks[row[i]].seen = false;
            int head = 0, tail = 0;
            auto visit = [&](int c) {
                marks[c].seen = true;
                queue[tail++] = c;
            };
            for (int i = 0; i < length; ++i) {
                int start = row[i];
                if (marks[start].seen || !o.hidden(start)) continue;
                visit(start);
                if (edge)
                    for (int j = i + 1; j < length; ++j) {
                        int c = row[j];
                        if (marks[c].seen || !o.hidden(c) || line(c) != line(start)) break;
                        visit(c);
                    }
                while (head < tail) {
                    int end = tail;
                    for (; head < end; ++head) {
                        int c = queue[head];
                        const Ordering::Uses &near = neighbors[c];
                        for (int j = 0; j < near.count; ++j)
                            if (!marks[near.ids[j]].seen) visit(near.ids[j]);
                    }
                    std::sort(queue.data + end, queue.data + tail, [&](int a, int b) { return g.rank[a] < g.rank[b]; });
                }
            }
            for (int i = 0; i < length; ++i)
                if (!marks[row[i]].seen) visit(row[i]);
            for (int i = 0; i < length; ++i)
                g.rank[queue[i]] = i;
            if (!consider()) return false;
        }
    }
    std::fill_n(g.rank.data, n, -1);
    for (int i = 0; i < length; ++i) g.rank[g.steps[i].cell] = i;
    if (g.variables.size > 1)
        std::sort(g.variables.data, g.variables.data + g.variables.size,
                  [&](Variable a, Variable b) { return a.first != b.first ? a.first < b.first : g.rank[a.cell] < g.rank[b.cell]; });
    // 选序结束后差分表不再使用，改存各未知格对应的变量编号。
    for (int i = 0; i < (int)g.variables.size; ++i) delta[g.variables[i].cell] = i;
    return true;
}

template <bool Cancellable, class Graph>
bool EndgameFilter::build(Cancellation *task, Position::State &position, Position::Pool &positions,
                          zini::Ratio minThrP, Graph &g, std::uint64_t &memoryLeft) {
    using Cell = Workspace::Graph::Cell;
    Workspace::Graph::Ordering &ordering = g.ordering;
    vector<int> &state = ordering.state;
    const probability::ObservedBoard::Result &board = position.board;
    int rows = board.cells.rows(), cols = board.cells.cols(), n = rows * cols;
    if (!g.neighbors.reset(rows, cols, memoryLeft) || !g.rank.resize(n, memoryLeft) || !state.resize(n, memoryLeft)) return false;
    for (int i = 0; i < n; ++i) {
        state[i] = (int)board.cells[0][i];
        if (state[i] != (int)Cell::Hidden || !position.basic.marks.rows()) continue;
        probability::Basic::Mark mark = position.basic.marks[0][i];
        if (mark == probability::Basic::Mark::F) state[i] = (int)Cell::ForcedMine;
        if (mark == probability::Basic::Mark::S) state[i] = (int)Cell::ForcedSafe;
    }
    // 排序前先合并全局雷数推导出的确定格。只在根筛摆法上限的整数范围内使用概率端点。
    if (position.basic.marks.rows()) {
        const Position::ProbabilityResult probability = Position().analyzeProbability(position, positions);
        if (Cancellation::Check().cancelled()) return false;
        if (probability.totalWays > 0 && probability.totalWays <= std::numeric_limits<int>::max()) {
            Position().safeCells(position, probability, positions.probabilities, [&](int c) { state[c] = (int)Cell::ForcedSafe; });
            Position().mineCells(position, probability, positions.probabilities, [&](int c) { state[c] = (int)Cell::ForcedMine; });
        }
    }
    if (!order(g, board.totalMines, position.clicks() + (position.remainingSafe() > 0), minThrP, memoryLeft)) return false;
    g.remaining = board.totalMines - (int)g.fixed.size;
    if ((!g.steps.size && position.remainingSafe()) || g.remaining < 0 || g.remaining > g.variables.size) {
        g.remaining = -1;
        return true;
    }
    const vector<int> &variableId = ordering.delta;
    if (!g.effects.resize(g.variables.size, memoryLeft)) return false;
    std::fill_n(g.effects.data, g.effects.size, Workspace::Graph::Placement{});
    int free = g.variables.size;
    for (int i = 0; i < g.steps.size; ++i) {
        if constexpr (Cancellable)
            if (!(i & 1023) && !task->running()) return false;
        Workspace::Graph::Step &s = g.steps[i];
        s.equation = -1;
        if (state[s.cell] > 8) continue;
        int need = state[s.cell], ids[8], count = 0;
        for (int k : g.neighbors.adjacent(s.cell)) {
            if (state[k] == (int)Cell::Hidden) ids[count++] = variableId[k];
            if (state[k] == (int)Cell::ForcedMine) --need;
        }
        if (need < 0 || need > count) {
            g.remaining = -1;
            return true;
        }
        if (!count) continue;
        // 互不相交的数字各自锁定雷数，剩下的雷只能落在未预留的格子中。
        bool disjoint = true;
        for (int a = 0; a < count; ++a) disjoint &= !g.effects[ids[a]].reserved;
        if (disjoint) {
            g.remaining -= need;
            free -= count;
            for (int a = 0; a < count; ++a) g.effects[ids[a]].reserved = true;
        }
        s.equation = g.needs.size;
        if (!g.needs.push_back(need, memoryLeft)) return false;
        for (int a = 0; a < count; ++a) {
            int capacity = 0;
            for (int b = 0; b < count; ++b) capacity += ids[b] > ids[a];
            Workspace::Graph::Placement &p = g.effects[ids[a]];
            p.rules[p.count++] = {s.equation, capacity};
        }
    }
    if (g.remaining > free) g.remaining = -1;
    for (int i = 0; i < g.effects.size; ++i)
        if (!g.effects[i].reserved) g.variables[i].lastFree = --free;

    // 每个位从第一次使用保留到最后一次使用。已扫过且未来影响完全相同的变量只需保留雷数。
    auto schedule = [&](const DynamicBitset &paid) {
        Workspace::Graph::Ordering &o = ordering;
        const int width = g.width;
        using Uses = Workspace::Graph::Ordering::Uses;
        vector<int> &live = o.live, &slot = o.slot;
        if (!live.resize(width, memoryLeft) || !slot.resize(state.size, memoryLeft)) return false;
        std::fill_n(live.data, live.size, -1);
        std::fill_n(slot.data, slot.size, -1);
        vector<Uses> &uses = o.uses;
        if (!uses.resize(width, memoryLeft)) return false;
        int v = 0;
        for (int i = 0; i < (int)g.steps.size; ++i) {
            Workspace::Graph::Step &s = g.steps[i];
            int c = s.cell;
            s.expireBegin = g.expires.size;
            for (int j = 0; j < width; ++j) {
                Uses &u = uses[j];
                u.count = 0;
                u.grouped = false;
                if (live[j] < 0) continue;
                const Workspace::Graph::Variable &a = g.variables[live[j]];
                if (a.last < i) {
                    live[j] = -1;
                    if (!g.expires.push_back(j, memoryLeft)) return false;
                    continue;
                }
                if (g.rank[a.cell] >= i) continue;
                for (int k : g.neighbors.adjacent(a.cell))
                    if (o.hidden(k) && g.rank[k] >= i)
                        u.ids[u.count++] = k;
            }
            s.expireEnd = g.expires.size;
            s.groupBegin = g.groups.size;
            for (int j = 0; j < width; ++j) {
                const Uses &u = uses[j];
                if (!u.count || u.grouped) continue;
                bool first = true;
                for (int k = j + 1; k < width; ++k) {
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
                Workspace::Graph::Variable &a = g.variables[v];
                int j = (int)(std::find(live.data, live.data + live.size, -1) - live.data);
                slot[a.cell] = a.slot = j;
                live[j] = v++;
            }
            s.end = v;
            s.digit = state[c];
            s.mine = state[c] == (int)Cell::ForcedMine;
            s.paid = paid.test(c);
            s.own = slot[c];
            s.start = s.own >= 0 ? g.variables[live[s.own]].first : -1;
            s.hidden = s.fixedNear = s.count = 0;
            for (int j : g.neighbors.adjacent(c)) {
                s.hidden += state[j] > 8;
                s.fixedNear += state[j] == (int)Cell::ForcedMine;
                if (o.hidden(c) && state[j] == (int)Cell::Hidden)
                    s.neighbors[s.count++] = slot[j];
            }
        }
        return true;
    };
    if (!schedule(position.usedFlags)) return false;
    memoryLeft += ordering.release();
    return true;
}

template <class Graph, class Window, class Zeros>
bool EndgameFilter::project(const Graph &g, Window &window, Zeros &zeros, std::uint64_t &memoryLeft) {
    if (!zeros.steps.resize(g.steps.size, memoryLeft) || !zeros.labels.resize(g.steps.size + 2, memoryLeft)) return false;
    for (int i = 0; i < zeros.steps.size; ++i) {
        const Workspace::Graph::Step &s = g.steps[i];
        zeros.steps[i].active = !s.mine && !(s.covered && s.digit > 0 && s.digit <= 8);
    }
    zeros.width = 0;
    for (int i = 0; i < zeros.steps.size; ++i) {
        BvCounter::Step &s = zeros.steps[i];
        if (!s.active) continue;
        int last = i;
        s.count = 0;
        for (int cell : g.neighbors.adjacent(g.steps[i].cell)) {
            int k = g.rank[cell];
            if (k < 0 || !zeros.steps[k].active) continue;
            if (k < i) {
                int slot = zeros.steps[k].slot;
                s.near[s.count++] = {slot, zeros.labels[slot] == i};
            }
            last = std::max(last, k);
        }
        s.slot = -1;
        if (last > i) {
            int slot = 0;
            while (slot < zeros.width && zeros.labels[slot] > i) ++slot;
            if (slot == zeros.width) ++zeros.width;
            zeros.labels[slot] = last;
            s.slot = slot;
        }
    }

    vector<Workspace::Window::Layer> &layers = window.layers;
    vector<unsigned long long> &masks = window.masks, &data = window.data;
    vector<char> &shown = window.shown;
    int &words = window.words;
    if (!layers.resize(g.steps.size, memoryLeft)) return false;
    std::fill_n(layers.data, layers.size, Workspace::Window::Layer{});
    int count = 0, width = 0;
    for (int i = 0; i < (int)layers.size; ++i) {
        const Workspace::Graph::Step &s = g.steps[i];
        bool revealed = s.digit <= 8;
        Workspace::Window::Layer &l = layers[i];
        l.active = revealed ? s.hidden - s.digit >= 2 : !s.mine && (!s.fixedNear || s.hidden - s.fixedNear >= 2);
        if (revealed ? !l.active : s.mine && s.paid) continue;
        l.rank = count++;
    }
    auto future = [&]<class Visit>(int i, Visit visit) {
        for (int j : g.neighbors.adjacent(g.steps[i].cell)) {
            int k = g.rank[j];
            if (k > i && layers[k].rank >= 0) visit(k, layers[k].rank - layers[i].rank);
        }
    };
    for (int i = 0; i < (int)layers.size; ++i)
        if (layers[i].rank >= 0) future(i, [&](int, int offset) { width = std::max(width, offset); });
    // 接触集合只需覆盖本格、后续邻格与一个永久起点。
    words = (width + 2LL + 63) / 64;
    if (!masks.resize((mss::size_t)count * 3 * words, memoryLeft)) return false;
    std::fill_n(masks.data, masks.size, 0);

    if (!shown.resize(count, memoryLeft)) return false;
    for (int i = 0; i < (int)layers.size; ++i) {
        Workspace::Window::Layer &l = layers[i];
        if (l.rank < 0) continue;
        shown[l.rank] = g.steps[i].digit <= 8;
        l.offset = (mss::size_t)l.rank * 3 * words;
        future(i, [&](int k, int offset) {
            unsigned long long bit = 1ULL << (offset % 64);
            masks[l.offset + offset / 64] |= bit;
            if (layers[k].active) masks[l.offset + words + offset / 64] |= bit;
            const Workspace::Graph::Step &neighbor = g.steps[k];
            ++l.adjacent;
            if (neighbor.digit <= 8) ++l.shown;
            if (neighbor.mine) ++l.fixed;
            if (neighbor.own < 0) return;
            if (neighbor.start <= i) {
                if (neighbor.paid) l.paidSlots |= 1 << l.variables;
                l.slots[l.variables++] = neighbor.own;
            } else if (neighbor.paid)
                ++l.pendingPaid;
        });
    }
    for (int i = 0; i < count; ++i)
        for (int k = 1; k <= width && i + k < count; ++k)
            if (shown[i + k]) masks[((mss::size_t)i * 3 + 2) * words + k / 64] |= 1ULL << (k % 64);

    if (!data.resize(2 * words, memoryLeft)) return false;
    std::fill_n(data.data, data.size, 0);
    data[words - 1] = data[2 * words - 1] = Window::anchor;
    Workspace::Window::Transition root;
    return window.intern({0, 1, 0, 0, 0}, 0, root, memoryLeft);
}

template <class Window, class Cell, class Layer>
bool EndgameFilter::transition(Window &window, unsigned id, Cell cell, const Layer &layer, std::uint64_t &memoryLeft) {
    using Word = zini::FrontierRule::Word;
    const int words = window.words;
    const Word anchor = Window::anchor;
    vector<Word> &masks = window.masks, &data = window.data, &scratch = window.scratch;
    vector<Workspace::Window::Cache> &bank = window.transitions[(int)cell];
    const int epoch = layer.rank + 1;
    if (id >= bank.size) {
        mss::size_t first = bank.size;
        if (!bank.resize(window.states.size, memoryLeft)) return false;
        for (; first < bank.size; ++first)
            bank[first].epoch = 0;
    }
    Workspace::Window::Cache &cache = bank[id];
    const mss::size_t stride = 3 * words;
    if (cache.epoch && std::equal(masks.data + layer.offset, masks.data + layer.offset + stride,
                                  masks.data + (cache.epoch - 1) * stride)) {
        cache.epoch = epoch;
        return true;
    }
    Workspace::Window::Choices &result = cache.edges;
    const Workspace::Window::State row = window.states[id];
    // 一次预留两个后继，保证 visit 期间源行地址不变。
    const mss::size_t mark = data.size;
    const mss::size_t capacity = (mss::size_t)(row.groups + row.numbers + row.mines + 3) * words;
    if (!data.resize(mark + 2 * capacity, memoryLeft) || !scratch.resize((row.groups + 2LL) * words, memoryLeft)) return false;
    data.size = mark;
    auto apply = [&]<class Width>(Width width) {
        const int n = row.numbers + row.mines;
        const Word *old = data.data + row.offset;
        const Word *adjacent = masks.data + layer.offset, *shown = adjacent + 2 * width;
        const bool optional = cell == Cell::HiddenCenter || cell == Cell::RevealedCenter;
        const bool reached = (old[width] & 1) || cell == Cell::RevealedCenter;
        const bool touched = (old[0] & 1) || reached;
        const bool digit = !touched && (cell == Cell::Number || cell == Cell::HiddenCenter);
        const bool mine = !touched && cell == Cell::Mine;
        const Word *terms = old + (1 + row.groups) * width;
        auto empty = [width](const Word *p) {
            return std::all_of(p, p + width, [](Word x) { return x == 0; });
        };
        // 每个未付项只存还能处理它的中心集合。最低位命中即由本次双击结算。
        zini::FrontierRule::Charge charge{-(int)digit, 0, digit && !empty(adjacent + width), 0, 0, false};
        for (int i = 0; i < n; ++i) {
            const Word *p = terms + i * width;
            if (!(p[0] & 1)) continue;
            charge.delta += i < row.numbers ? -1 : 1;
            if (p[0] != 1 || std::any_of(p + 1, p + width, [](Word x) { return x != 0; }))
                ++(i < row.numbers ? charge.overlap : charge.shared);
        }
        auto contact = [&](int w) {
            Word center = w == 0;
            Word seed = cell == Cell::RevealedCenter && w == width - 1 ? anchor : 0;
            return zini::FrontierRule::Contact{center | seed, center, 0, adjacent[w] & ~(reached ? shown[w] : 0ULL), 0};
        };
        if (optional)
            for (int w = 0; w < width; ++w) charge.risk += CountBits()(adjacent[w] & ~shown[w] & ~old[w]);
        result = {{0, -1}, {0, -1}, {}};
        auto settle = [&](Word *src, int total, int groups, bool selected, zini::FrontierRule::Bound bound) {
            Workspace::Window::State part{data.size, groups, 0, 0, 0};
            Word *reach = data.data + part.offset, *free = reach + width, *out = free + width;
            auto shift = [width](const Word *x, Word *y) {
                for (int w = 0; w < width; ++w) y[w] = (x[w] >> 1) | (w + 1 < width ? x[w + 1] << 63 : 0);
            };
            int cost = total - groups;
            // 扫描前进一格。免费组始终排在首位，已揭中心无需保留在免费组中。
            for (int j = 0; j < groups; ++j) {
                const Word *x = src + j * width;
                if (x[width - 1] & anchor)
                    shift(x, free);
                else {
                    shift(x, out);
                    out += width;
                }
            }
            free[width - 1] &= ~(anchor >> 1);
            shift(shown, reach);
            for (int w = 0; w < width; ++w) {
                free[w] &= ~reach[w];
                reach[w] |= free[w];
            }
            // 被免费组或别的组覆盖时，只需记一个待开数字。
            auto subset = [width](const Word *a, const Word *b) {
                for (int w = 0; w < width; ++w)
                    if (a[w] & ~b[w]) return false;
                return true;
            };
            Word *digits = out;
            for (Word *x = free + width; x < digits;) {
                bool covered = subset(x, reach);
                for (Word *y = free + width; !covered && y < digits; y += width)
                    if (x != y && subset(x, y)) covered = true;
                if (covered) {
                    digits -= width;
                    if (x != digits) std::swap_ranges(x, x + width, digits);
                    --part.groups;
                    ++part.numbers;
                } else
                    x += width;
            }
            // 先收集数字，再将接触集合相同的数字和旗配对，每对恰付一击。
            for (int i = -(int)digit; i < n + (int)mine; ++i) {
                const bool fresh = i < 0 || i == n;
                const Word *p = fresh ? adjacent + width : terms + i * width;
                if (selected && (fresh || (p[0] & 1))) continue;
                shift(p, out);
                if (empty(out)) continue;
                if (i < row.numbers) {
                    --cost;
                    ++part.numbers;
                } else {
                    Word *end = digits + part.numbers * width, *match = digits;
                    while (match != end && !std::equal(out, out + width, match)) match += width;
                    if (match != end) {
                        --part.numbers;
                        out -= width;
                        if (match != end - width) std::copy_n(end - width, width, match);
                        if (out != end - width) std::copy_n(out, width, end - width);
                        ++cost;
                        continue;
                    }
                    ++part.mines;
                }
                out += width;
            }
            auto sort = [width](Word *begin, int count) {
                for (int i = 1; i < count; ++i)
                    for (Word *x = begin + i * width; x > begin && std::lexicographical_compare(x, x + width, x - width, x); x -= width)
                        std::swap_ranges(x, x + width, x - width);
            };
            sort(free + width, part.groups - 1);
            sort(digits, part.numbers);
            sort(digits + part.numbers * width, part.mines);
            free[width - 1] |= anchor;
            std::copy_n(free, width, reach);
            for (Word *x = free + width; x < digits; x += width)
                for (int w = 0; w < width; ++w) reach[w] |= x[w];
            data.size = out - data.data;
            Workspace::Window::Transition edge;
            if (!window.intern(part, cost, edge, memoryLeft)) return false;
            if (selected) result.bound.minSafe = bound.minSafe;
            else result.bound.minMines = bound.minMines;
            if (result.first.cost < 0)
                result.first = edge;
            else if (result.first.state == edge.state)
                result.first.cost = std::min(result.first.cost, edge.cost);
            else
                result.second = edge;
            return true;
        };
        const int before = row.groups + row.numbers + digit + (touched && cell == Cell::Mine);
        return zini::FrontierRule().visit(width, old + width, row.groups, before, scratch.data, scratch.data + width,
                                    cell != Cell::Active, optional || cell == Cell::Active, charge, contact, settle);
    };
    const bool ok = words == 1 ? apply(std::integral_constant<int, 1>{}) : apply(words);
    if (ok) cache.epoch = epoch;
    return ok;
}

// 决策图的分支读取、合并与裁剪共用同一套边权约定。只有 apply 需要区分两种运算及取消检查。
struct EndgameFilter::Merge {
    using Diagram = Workspace::DecisionDiagram;
    using Edge = Diagram::Edge;
    using Node = Diagram::Node;

    Edge branch(Edge edge, const vector<Node> &nodes, int variable, bool mine) {
        const Node &current = nodes[edge.node];
        if (current.variable != variable) return edge;
        Edge next = current.branches[mine];
        if (next.node) next.value += edge.value;
        return next;
    }

    bool choice(Diagram &diagram, int variable, Edge safe, Edge mine, Edge &result, std::uint64_t &memoryLeft) {
        if (safe == mine) {
            result = safe;
            return true;
        }
        const int common = !safe.node ? mine.value : !mine.node ? safe.value : std::min(safe.value, mine.value);
        if (safe.node) safe.value -= common;
        if (mine.node) mine.value -= common;
        const Diagram::Key key{safe, mine, variable};
        unsigned *known = diagram.tables.index.getOrInsert(key, memoryLeft);
        if (!known) return false;
        if (!*known) {
            vector<Node> &nodes = diagram.nodes;
            if (nodes.size > std::numeric_limits<unsigned>::max()) return false;
            *known = nodes.size;
            const int maximum = std::max(safe.value + nodes[safe.node].maximum, mine.value + nodes[mine.node].maximum);
            if (!nodes.push_back({{safe, mine}, variable, maximum}, memoryLeft)) return false;
        }
        result = {*known, common};
        return true;
    }

    // 按雷图取两条策略的较小击数，或按 3BV 后缀和当前余额裁剪。
    template <bool filtering, bool Cancellable>
    bool apply(Cancellation *task, Diagram &output, const Diagram &other, Edge &answer, Edge b,
               long long balance, Diagram::Weights weights, std::uint64_t &memoryLeft) {
        Edge a = answer;
        const vector<Node> &nodes = output.nodes;
        Diagram::Tables &tables = output.tables;
        const vector<Node> &right = other.nodes;
        vector<Diagram::Frame> &stack = tables.stack;
        vector<Diagram::Cached> &cache = filtering ? tables.limits : tables.minima;
        auto indexOf = [&](U128 key) {
            return splitmix64(key.lo ^ key.hi * 0x9e3779b97f4a7c15ULL) & (cache.size - 1);
        };
        auto descend = [&](Edge &valueOut) -> bool {
            int offset;
            if constexpr (filtering) {
                const Node &clicks = nodes[a.node], &bv = right[b.node];
                balance += weights.bv * b.value - weights.click * a.value;
                if (!a.node || !b.node || balance + weights.bv * bv.maximum < 0) {
                    valueOut = {0, 0};
                    return true;
                }
                if (balance >= weights.click * clicks.maximum) {
                    valueOut = a;
                    return true;
                }
                offset = a.value;
                a.value = b.value = 0;
            } else {
                if (!a.node || !b.node || a.node == b.node) {
                    valueOut = !a.node || (b.node && b.value < a.value) ? b : a;
                    return true;
                }
                if (a.node > b.node) std::swap(a, b);
                offset = std::min(a.value, b.value);
                a.value -= offset;
                b.value -= offset;
            }

            unsigned long long delta = filtering ? (unsigned long long)(balance) : (unsigned long long)(a.value - b.value);
            const U128 key{((unsigned long long)a.node << 32) | b.node, delta};
            if (cache.size) {
                const Diagram::Cached &entry = cache[indexOf(key)];
                if (entry.key == key) {
                    valueOut = entry.value;
                    if (valueOut.node) valueOut.value += offset;
                    return true;
                }
            }
            int variable = std::min(nodes[a.node].variable, right[b.node].variable);
            if (!stack.push_back({a, b, {}, balance, key, variable, offset, false}, memoryLeft)) return false;
            a = branch(a, nodes, variable, false);
            b = branch(b, right, variable, false);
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
                Diagram::Frame &f = stack[stack.size - 1];
                if (!f.second) {
                    f.safe = result;
                    f.second = true;
                    a = branch(f.a, nodes, f.variable, true);
                    b = branch(f.b, right, f.variable, true);
                    balance = f.balance;
                    break;
                }
                if (!choice(output, f.variable, f.safe, result, result, memoryLeft)) return false;
                // 运算结果允许覆盖，冲突时重新计算。节点唯一表仍保留全部节点。
                if (cache.size < nodes.size * 2) {
                    mss::size_t oldSize = cache.size;
                    mss::size_t n = std::bit_ceil((unsigned long long)nodes.size * 2);
                    if (!cache.resize(n, memoryLeft)) return false;
                    for (mss::size_t i = oldSize; i < n; ++i)
                        cache[i] = {};
                }
                cache[indexOf(f.key)] = {f.key, result};
                if (result.node) result.value += f.offset;
                --stack.size;
            }
        }
    }
};

template <bool Cancellable, class Graph, class Diagram, class Plan>
bool EndgameFilter::prepare(Cancellation *task, const Graph &g, Diagram &bv, Plan &plan, std::uint64_t &memoryLeft) {
    using Cell = Workspace::Window::Cell;
    using Level = typename Plan::Level;
    Workspace::Window &geometry = plan.geometry;
    vector<Workspace::Action> &scan = plan.scan;
    std::unique_ptr<Level[]> &history = plan.history;
    Workspace &workspace = getWorkspace();
    Workspace::Links &links = workspace.links;
    Workspace::Zeros &zeros = workspace.zeros;
    if (!bv.reset(memoryLeft) || !project(g, geometry, zeros, memoryLeft)) return false;
    int v = 0;
    for (int i = 0; i < g.steps.size; ++i) {
        const int end = g.steps[i].end;
        const bool click = geometry.layers[i].rank >= 0;
        if (v == end && (click || zeros.steps[i].active) && !scan.push_back({i, i, -1, click}, memoryLeft)) return false;
        for (; v < end; ++v)
            if (!scan.push_back({i, i, v, click && v + 1 == end}, memoryLeft)) return false;
    }
    for (int i = 1; i < scan.size; ++i)
        scan[i - 1].through = scan[i].at;

    const int mineWords = (g.width + 63) / 64, budget = mineWords + zeros.width;
    const int words = budget + 1 + (g.needs.size + 7) / 8;
    auto carry = [&](unsigned long long *p, int at) {
        const Workspace::Graph::Step &s = g.steps[at];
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
    };
    auto place = [&](int variable, int bit, unsigned long long *row, unsigned char *needs) {
        if (variable < 0) return true;
        const Workspace::Graph::Placement &effect = g.effects[variable];
        if (!effect.reserved) {
            row[budget] -= bit;
            if (row[budget] > (unsigned)g.variables[variable].lastFree) return false;
        }
        for (int k = 0; k < effect.count; ++k) {
            const Workspace::Graph::Rule &rule = effect.rules[k];
            needs[rule.index] -= bit;
            if (needs[rule.index] > rule.capacity) return false;
        }
        const int slot = g.variables[variable].slot;
        row[slot / 64] |= (unsigned long long)bit << (slot % 64);
        return true;
    };
    auto readDigit = [](const Workspace::Graph::Step &s, const unsigned long long *p) {
        if (s.mine || (s.own >= 0 && ((p[s.own / 64] >> (s.own % 64)) & 1))) return -1;
        if (s.digit <= 8) return s.digit;
        int n = s.fixedNear;
        for (int j = 0; j < s.count; ++j) {
            int k = s.neighbors[j];
            n += (p[k / 64] >> (k % 64)) & 1;
        }
        return n;
    };
    auto placeLayer = [&](int parity, const Workspace::Action &action, vector<Workspace::Group> &groups, vector<Workspace::Group> &successors) {
        vector<unsigned long long> &bits = links.pools[parity ^ 1];
        const vector<unsigned long long> &previous = links.pools[parity];
        bits.clear();
        mss::size_t count = 0;
        // 每个前驱至多两个后继。按层一次分配索引，直接用后继行校验冲突。
        const unsigned long long slots = std::bit_ceil((unsigned long long)groups.size << (1 + (action.variable >= 0)));
        if (!links.ids.resize(slots, memoryLeft)) return false;
        std::fill_n(links.ids.data, slots, 0);
        const Workspace::Graph::Step &s = g.steps[action.at];
        for (mss::size_t i = 0; i < groups.size; ++i) {
            if constexpr (Cancellable)
                if (!(i & 1023) && !task->running()) return false;
            Workspace::Group &group = groups[i];
            for (int bit = 0; bit < 1 + (action.variable >= 0); ++bit) {
                Workspace::Move &move = group.moves[bit];
                mss::size_t mark = bits.size;
                if (!bits.resize(mark + words, memoryLeft)) return false;
                unsigned long long *mines = bits.data + mark;
                std::copy_n(previous.data + i * words, words, mines);
                unsigned char *needs = (unsigned char *)(mines + budget + 1);
                if (!place(action.variable, bit, mines, needs)) {
                    bits.size = mark;
                    continue;
                }
                if (action.variable < 0 || action.variable + 1 == s.end) {
                    const int d = readDigit(s, mines);
                    if (zeros.steps[action.at].active)
                        move.gain = BvCounter().advance(zeros.steps[action.at], d, mines + mineWords, zeros.width, zeros.labels);
                    if (action.resolve) {
                        const bool shown = s.digit <= 8;
                        if (d < 0)
                            move.kind = s.paid ? Cell::Passive : Cell::Mine;
                        else if ((shown || d > 0) && s.hidden - d >= 2) {
                            move.kind = shown ? Cell::RevealedCenter : Cell::HiddenCenter;
                            const Workspace::Window::Layer &layer = geometry.layers[action.at];
                            // 未定旗位仍影响周围数字。预算只扣必然还要支付的旗费。
                            const int need = s.equation < 0 ? 0 : needs[s.equation];
                            int remaining = layer.fixed + need;
                            int unpaid = layer.fixed + std::max(0, need - layer.pendingPaid);
                            for (int k = 0; k < layer.variables; ++k) {
                                const int slot = layer.slots[k];
                                const int mine = (mines[slot / 64] >> (slot % 64)) & 1;
                                remaining += mine;
                                if (!(layer.paidSlots & (1 << k))) unpaid += mine;
                            }
                            move.unpaid = unpaid;
                            move.safe = layer.adjacent - remaining - (shown ? layer.shown : 0);
                        } else
                            move.kind = shown ? Cell::Passive : d ? Cell::Number : Cell::Active;
                    }
                }
                for (int j = action.at + 1; j <= action.through; ++j)
                    carry(mines, j);
                unsigned long long hash = 0;
                for (int k = 0; k < words; ++k) hash = (hash ^ mines[k]) * 0x9e3779b97f4a7c15ULL;
                mss::size_t slot = splitmix64(hash) & (slots - 1);
                while (mss::size_t id = links.ids[slot]) {
                    if (std::equal(mines, mines + words, bits.data + (id - 1) * words)) break;
                    slot = (slot + 1) & (slots - 1);
                }
                mss::size_t &id = links.ids[slot];
                if (!id) id = ++count;
                else bits.size = mark;
                move.destination = id;
            }
        }
        if (!successors.resize(count, memoryLeft)) return false;
        std::fill_n(successors.data, count, Workspace::Group{});
        return true;
    };
    const int count = scan.size;
    const unsigned long long bytes = (scan.size + 1) * sizeof(Level);
    if (bytes > memoryLeft) return false;
    memoryLeft -= bytes;
    history = std::make_unique<Level[]>(scan.size + 1);
    Level &start = history[0];
    if (!links.pools[0].resize(words, memoryLeft)) return false;
    std::fill_n(links.pools[0].data, words, 0);
    links.pools[0][budget] = g.remaining;
    if (g.needs.size) std::memcpy(links.pools[0].data + budget + 1, g.needs.data, g.needs.size);
    if (!start.groups.push_back({}, memoryLeft)) return false;
    start.groups[0].end = 1;
    for (int i = 0; i < count; ++i)
        if (!placeLayer(i & 1, scan[i], history[i].groups, history[i + 1].groups)) return false;
    memoryLeft += zeros.steps.release() + zeros.labels.release();
    links.release(memoryLeft);

    // 每组只保留相对于最小 3BV 的增量。公共部分退给前驱，即使两条入边得分不同也能共享后缀。
    auto reduce = [&](int depth) {
        const int parity = depth & 1;
        vector<Workspace::Group> &groups = history[depth].groups;
        vector<Workspace::Links::Suffix> &suffix = links.suffix[parity];
        vector<mss::size_t> &slots = links.ids;
        if (!suffix.resize(groups.size, memoryLeft) || !slots.resize(std::bit_ceil(2ULL * groups.size), memoryLeft)) return false;
        std::fill_n(slots.data, slots.size, 0);
        mss::size_t kept = 0;
        for (mss::size_t i = 0; i < groups.size; ++i) {
            if constexpr (Cancellable)
                if (!(i & 1023) && !task->running()) return false;
            Workspace::Group &row = groups[i];

            Workspace::DecisionDiagram::Edge value{1, 0};
            if (depth < count) {
                Workspace::DecisionDiagram::Edge edges[2]{};
                for (int bit = 0; bit < 2; ++bit) {
                    Workspace::Move &move = row.moves[bit];
                    if (!move.destination) continue;
                    const Workspace::Links::Suffix &child = links.suffix[parity ^ 1][move.destination - 1];
                    if (!child.bv.node) {
                        move = {};
                        continue;
                    }
                    move.destination = child.group;
                    move.gain += child.bv.value;
                    move.future = bv.nodes[child.bv.node].maximum;
                    edges[bit] = {child.bv.node, move.gain};
                }
                const int variable = scan[depth].variable;
                if (variable < 0)
                    value = edges[0];
                else if (!Merge().choice(bv, variable, edges[0], edges[1], value, memoryLeft))
                    return false;
                for (Workspace::Move &move : row.moves)
                    if (move.destination) move.gain -= value.value;
            }
            row.bv = value.node;
            unsigned long long hash = row.bv;
            for (Workspace::Move &move : row.moves) {
                unsigned actions = (unsigned)move.kind;
                hash = splitmix64(hash ^ ((unsigned long long)move.destination << 16 | actions));
            }
            mss::size_t slot = hash & (slots.size - 1);
            while (mss::size_t id = slots[slot]) {
                const Workspace::Group &other = groups[id - 1];
                if (row.bv == other.bv && row.moves[0] == other.moves[0] && row.moves[1] == other.moves[1]) break;
                slot = (slot + 1) & (slots.size - 1);
            }
            if (!slots[slot]) {
                groups[kept++] = row;
                slots[slot] = kept;
            }
            suffix[i] = {slots[slot], value};
        }
        groups.size = kept;
        return true;
    };

    for (int i = count; i >= 0; --i)
        if (!reduce(i)) return false;
    bv.root = links.suffix[0][0].bv;
    bv.root.value += g.knownBV;
    bv.tables.release(memoryLeft);
    links.release(memoryLeft);
    return true;
}

template <bool Cancellable, class Plan, class Diagram>
bool EndgameFilter::solve(Cancellation *task, Plan &plan, const Diagram &bv, Diagram &output,
                          int spent, zini::Ratio minThrP, std::uint64_t &memoryLeft) {
    using Money = typename Plan::Money;
    using Level = typename Plan::Level;
    using Edge = Workspace::DecisionDiagram::Edge;
    Workspace::Window &geometry = plan.geometry;
    const vector<Workspace::Action> &scan = plan.scan;
    Level *history = plan.history.get();
    Workspace &workspace = getWorkspace();
    vector<mss::size_t> &index = workspace.index;
    vector<Edge> (&answers)[2] = workspace.answers;
    Level &start = history[0];
    const int count = scan.size;
    if (!bv.root.node) return true;
    const int maximum = bv.root.value + bv.nodes[bv.root.node].maximum;
    if (minThrP.numerator && zini::Scoring().budget(maximum, minThrP) < spent) return true;
    const typename Diagram::Weights weights{minThrP.numerator ? minThrP.denominator : 0, minThrP.numerator};
    const long long initial = weights.bv * bv.root.value - weights.click * spent;
    const long long spread = weights.bv * bv.nodes[bv.root.node].maximum;
    // 门槛低，或最小 3BV 扣除已用点击后仍有较多余量时，回溯中反复筛选共享后缀收益小。
    // 这些局面在根节点统一筛选，两种时机都使用原门槛。
    const bool filterAtRoot = minThrP <= zini::Ratio(120, 100) || initial >= spread / 2;
    if (!output.reset(memoryLeft) || !start.visits.push_back({0, (Money)initial}, memoryLeft)) return false;

    auto advance = [&]<class Save>(const Workspace::Action &action, const Workspace::Move &move, unsigned state, long long balance, Save save) {
        const long long available = balance + weights.bv * move.future;
        if (available < 0) return true;
        if (!action.resolve) return save(Workspace::Window::Transition{state, 0});
        const Workspace::Window::Layer &layer = geometry.layers[action.at];
        const vector<Workspace::Window::Cache> &bank = geometry.transitions[(int)move.kind];
        if ((state >= bank.size || bank[state].epoch != layer.rank + 1) &&
            !transition(geometry, state, move.kind, layer, memoryLeft)) return false;
        const Workspace::Window::Choices &options = bank[state].edges;
        const bool take = options.second.cost >= 0 && options.bound.take(move.safe);
        if ((!take || options.bound.skip(move.unpaid)) && weights.click * options.first.cost <= available && !save(options.first))
            return false;
        return !take || weights.click * (options.second.cost + move.unpaid) > available || save(options.second);
    };
    // 正推按后继分组，只传播最大余额。倒推沿同一批入边，按每个前驱的实际余额裁剪。
    auto traverse = [&]<bool reverse>(int depth, vector<Edge> &heads, const vector<Edge> &tails) {
        const Workspace::Action &action = scan[depth];
        const int choices = 1 + (action.variable >= 0);
        Level &from = history[depth], &to = history[depth + 1];
        if constexpr (reverse) {
            if (!heads.resize(choices * from.visits.size, memoryLeft)) return false;
            std::fill_n(heads.data, heads.size, Edge{});
        } else {
            for (mss::size_t j = 0; j < from.groups.size; ++j) {
                if constexpr (Cancellable)
                    if (!(j & 1023) && !task->running()) return false;
                Workspace::Group &group = from.groups[j];
                if (group.begin == group.end) continue;
                for (int bit = 0; bit < choices; ++bit) {
                    const mss::size_t id = group.moves[bit].destination;
                    if (id) group.previous[bit] = std::exchange(to.groups[id - 1].incoming, 2 * j + bit + 1);
                }
            }
        }
        if constexpr (reverse)
            if (!index.resize(geometry.states.size, memoryLeft)) return false;
        std::fill_n(index.data, index.size, 0);
        for (mss::size_t j = 0; j < to.groups.size; ++j) {
            if constexpr (Cancellable)
                if (!(j & 1023) && !task->running()) return false;
            Workspace::Group &target = to.groups[j];
            if constexpr (reverse) {
                if (target.begin == target.end) continue;
                for (mss::size_t k = target.begin; k < target.end; ++k)
                    index[to.visits[k].state] = k + 1;
            } else target.begin = to.visits.size;
            for (mss::size_t link = target.incoming; link;) {
                const Workspace::Group &group = from.groups[(link - 1) / 2];
                const int bit = (link - 1) & 1;
                const Workspace::Move &move = group.moves[bit];
                link = group.previous[bit];
                for (mss::size_t at = group.begin; at < group.end; ++at) {
                    const typename Plan::Visit visit = from.visits[at];
                    const long long balance = visit.balance + weights.bv * move.gain;
                    auto save = [&](Workspace::Window::Transition next) {
                        const long long remain = balance - weights.click * next.cost;
                        if constexpr (!reverse) {
                            if (next.state >= index.size) {
                                const mss::size_t old = index.size;
                                if (!index.resize(geometry.states.size, memoryLeft)) return false;
                                std::fill(index.data + old, index.data + index.size, 0);
                            }
                            mss::size_t &id = index[next.state];
                            if (id <= target.begin) {
                                if (!to.visits.push_back({next.state, (Money)remain}, memoryLeft)) return false;
                                id = to.visits.size;
                            } else
                                to.visits[id - 1].balance = std::max(to.visits[id - 1].balance, (Money)remain);
                            return true;
                        }
                        const mss::size_t id = index[next.state];
                        if (id <= target.begin || id > target.end) return true;
                        Edge edge = tails[id - 1];
                        // 合流后只传播最大余额，回到每条入边时按实际余额筛选。
                        if (!filterAtRoot && remain < to.visits[id - 1].balance) {
                            if (!Merge().apply<true, Cancellable>(task, output, bv, edge, {target.bv, 0}, remain, weights, memoryLeft))
                                return false;
                            if (!edge.node) return true;
                        }
                        edge.value += next.cost;
                        Edge &best = heads[choices * at + bit];
                        if (!best.node) best = edge;
                        else if (!Merge().apply<false, Cancellable>(task, output, output, best, edge, 0, weights, memoryLeft))
                            return false;
                        return true;
                    };
                    if (!advance(action, move, visit.state, balance, save)) return false;
                }
            }
            if constexpr (!reverse) target.end = to.visits.size;
        }
        if constexpr (reverse) {
            mss::size_t kept = 0;
            for (mss::size_t j = 0; j < from.groups.size; ++j) {
                if constexpr (Cancellable)
                    if (!(j & 1023) && !task->running()) return false;
                Workspace::Group &group = from.groups[j];
                const mss::size_t begin = group.begin;
                group.begin = kept;
                for (mss::size_t k = begin; k < group.end; ++k) {
                    Edge head = heads[k * choices];
                    if (choices == 2 && !Merge().choice(output, action.variable, head, heads[2 * k + 1], head, memoryLeft)) return false;
                    if (!head.node) continue;
                    heads[kept] = head;
                    from.visits[kept++] = from.visits[k];
                }
                group.end = kept;
            }
            heads.size = kept;
            memoryLeft += to.release();
        }
        return true;
    };
    vector<Edge> *heads = answers, *tails = heads + 1;
    for (int i = 0; i < count; ++i) {
        if (!traverse.template operator()<false>(i, *heads, *tails)) return false;
        if (!history[i + 1].visits.size) return true;
    }
    if (!tails->resize(history[count].visits.size, memoryLeft)) return false;
    std::fill_n(tails->data, tails->size, Edge{1, 0});
    for (int i = count - 1; i >= 0; --i) {
        if (!traverse.template operator()<true>(i, *heads, *tails)) return false;
        if (!heads->size) return true;
        std::swap(heads, tails);
    }
    output.root = (*tails)[0];
    if (filterAtRoot)
        return Merge().apply<true, Cancellable>(task, output, bv, output.root, bv.root, -weights.click * spent, weights, memoryLeft);
    return true;
}

template <bool Cancellable, class Graph, class Diagram>
bool EndgameFilter::collect(Cancellation *task, Graph &g, const Diagram &bv, const Diagram &output,
                            Result &result, std::uint64_t &memoryLeft) {
    vector<Workspace::Graph::Frame> &stack = g.stack;
    vector<int> &mines = g.fixed;
    const vector<Workspace::DecisionDiagram::Node> &nodes = output.nodes;
    if (!stack.resize(g.variables.size + 1, memoryLeft)) return false;
    // 只保存仍需访问的有雷分支。沿唯一可行分支直接前进，回溯时一次恢复雷位前缀。
    Workspace::Graph::Frame current{bv.root, output.root, 0, 0};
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
            const Workspace::DecisionDiagram::Edge mine = Merge().branch(current.clicks, nodes, i, 1);
            if (mine.node)
                stack[pending++] = {Merge().branch(current.value, bv.nodes, i, 1), mine, i + 1, (int)mines.size};
            const Workspace::DecisionDiagram::Edge safe = Merge().branch(current.clicks, nodes, i, 0);
            if (safe.node) {
                current = {Merge().branch(current.value, bv.nodes, i, 0), safe, i + 1, 0};
                continue;
            }
        }
        if (!pending) break;
        current = stack[--pending];
        mines.size = current.mineCount;
        if (!mines.push_back(g.variables[current.at - 1].cell, memoryLeft)) return false;
    }
    return true;
}

EndgameFilter::Status EndgameFilter::filter(Position::State &position, Position::Pool &positions, zini::Ratio minThrP,
                                             std::uint64_t jointMemoryBytes, Result &result) {
    result.layouts.release();
    result.mines.data.release();
    assert_(minThrP.denominator > 0 && minThrP.numerator >= 0, "联合筛选门槛须为有限非负数");
    Workspace &workspace = getWorkspace();
    Workspace::Graph &graph = workspace.graph;
    Workspace::DecisionDiagram &bv = workspace.bv, &output = workspace.output;
    std::variant<std::monostate, Workspace::Plan<int>, Workspace::Plan<long long>> &plans = workspace.plan;
    std::uint64_t left = jointMemoryBytes;
    Cancellation::Check check;
    const bool ok = check.dispatch([&]<bool Cancellable>(Cancellation *task) {
        if constexpr (Cancellable)
            if (!task->running()) return false;
        if (!build<Cancellable>(task, position, positions, minThrP, graph, left)) return false;
        if (graph.remaining < 0) return true;
        const int spent = position.clicks();
        // 两种余额宽度共用一个工作区，求解后仅保留收集结果所需的节点。
        auto evaluate = [&]<class Money>() {
            using Plan = Workspace::Plan<Money>;
            Plan &plan = plans.emplace<Plan>();
            return prepare<Cancellable>(task, graph, bv, plan, left) &&
                   solve<Cancellable>(task, plan, bv, output, spent, minThrP, left);
        };
        const int maximum = graph.neighbors.cellCount();
        // 正余额至多为全盘 3BV 的权重。每格至多贡献一次激活和一次结算，负端还要计入已花击数。
        const long long maxClicks = spent + 2LL * graph.steps.size;
        const bool compact = 1LL * maximum * minThrP.denominator <= std::numeric_limits<int>::max() &&
                             (!minThrP.numerator || maxClicks <= -(long long)std::numeric_limits<int>::min() / minThrP.numerator);
        const std::uint64_t before = left;
        const bool solved = compact ? evaluate.template operator()<int>() : evaluate.template operator()<long long>();
        if (!solved || !output.root.node) return solved;
        workspace.releaseSearch();
        output.tables.release(left);
        left = before - bv.nodes.allocatedBytes() - output.nodes.allocatedBytes();
        output.root.value += spent;
        return collect<Cancellable>(task, graph, bv, output, result, left);
    });
    workspace.clear();
    if (ok && !check.cancelled()) return Status::Ok;
    result.layouts.release();
    result.mines.data.release();
    return check.cancelled() ? Status::Cancelled : Status::MemoryLimit;
}

} // 命名空间 mss::thrp
