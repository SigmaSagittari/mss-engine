#include "algo/zini_engine/dom/dom_solver.h"

#include <algorithm>
#include <numeric>
#include <bit>
#include <cstring>
#include <limits>
#include <memory>
#include <type_traits>
#include <utility>

#include "algo/zini_engine/base/click_plans.h"
#include "algo/zini_engine/base/scoring.h"
#include "algo/zini_engine/dom/frontier_rule.h"
#include "core/assert.h"
#include "core/compiler.h"
#include "core/datastructure/bit_mask.h"

namespace mss::zini {

struct Dom::Workspace {
    using Word = FrontierRule::Word;
    enum class Kind { None, Number, Zero, Flag, Anchor };

    struct Item {
        Kind kind;
        int first, last, slot;
        int count, left, weight;
        unsigned long long contacts;
        mss::size_t offset;
        Item() : kind(Kind::None), first(-1), last(-1), slot(-1), count(0), left(0), weight(0), contacts(0), offset(0) {}
    };

    // 计费项来自中心及其八邻格。已揭中心以一个免费起点替代自身的单开。
    struct Chord {
        // 危险：connect 为全盘写 bit，只为候选中心填前 size 项和前 degree 条边。容量与余量在下界和排序前分别写入。
        int items[9], size;
        int edges[8], degree; // 能直接互开的候选中心。归约后去掉已由零区或起点连接的边。
        int capacity, left;
        bool queued;
        unsigned long long numbers, flags, seeds, bit;

        span<const int> units() const { return {items, size}; }
        span<const int> neighbors() const { return {edges, degree}; }
        bool contains(int id) const { return std::find(items, items + size, id) != items + size; }
        bool adjacent(int c) const { return std::find(edges, edges + degree, c) != edges + degree; }
    };

    struct Component {
        int first, count, singles, lower;
        long long weight;
    };

    struct Choice {
        int center;
        mss::size_t previous;
    };

    struct Masks {
        Word active, fresh, numbers, flags, close, center, seeds, newSeeds, neighbors;
    };

    struct Cost {
        int singles, limit;
    };

    struct Path {
        mss::size_t first, cost;
        int layout, width, count, lower;
    };
    struct Branch {
        mss::size_t first, end, entries, data;
        int depth;
    };

    struct Sequence {
        vector<Masks> masks;
        vector<Cost> costs;
        vector<Path> paths;

        void clear() {
            masks.clear();
            costs.clear();
            paths.clear();
        }
    };

    struct Graph {
        Neighbors neighbors;
        ClickPlans::Frontier frontier;
        DynamicBitset mines, zeros, candidates;
        vector<Chord> chords;
        vector<Item> items;
        vector<Component> parts;
        vector<int> order, rank, members, queue, zeroId;
        vector<int> available, score, best, delta;
        int cells;

        void clearBoard() {
            frontier.hidden.resize(cells);
            frontier.hidden.setAll();
            frontier.centers.resize(cells);
            frontier.centers.clear();
        }

        bool reserve(int rows, int cols, std::uint64_t &left) {
            const mss::size_t n = (mss::size_t)rows * cols;
            // 五个位集均从空缓冲开始，首次按实际字数分配。
            if (!neighbors.reset(rows, cols, left)) return false;
            const std::uint64_t bytes = 5ULL * ((n - 1) / 64 + 1) * sizeof(std::uint64_t);
            if (bytes > left || n >= std::numeric_limits<mss::size_t>::max() / (mss::size_t)sizeof(Chord)) return false;
            left -= bytes;
            cells = n;
            clearBoard();
            candidates.resize(n);
            zeros.resize(n);
            mines.resize(n);
            return queue.resize(n, left) && zeroId.resize(n, left) && order.resize(n, left) &&
                   rank.resize(n, left) && chords.resize(n, left) && items.resize(n + 1, left) &&
                   parts.resize(n, left) && best.resize(n, left) && delta.resize(n, left) &&
                   members.resize(9 * n, left) && score.resize(n, left) && available.resize(n + 1, left);
        }

        void initialize(int rows, int cols, const Position::State *position) {
            neighbors.reset(rows, cols);
            cells = neighbors.cellCount();
            if (position) {
                const probability::ObservedBoard::Result &board = position->board;
                assert_(board.cells.rows() == rows && board.cells.cols() == cols, "雷图与观测尺寸不同");
                ClickPlans().build(neighbors, board, frontier);
            } else clearBoard();
        }

        void load(const Grid<char> &layout, const Position::State *position) {
            initialize(layout.rows(), layout.cols(), position);
            mines.resize(cells);
            mines.clear();
            frontier.hidden.forEachSetBit([&](int i) {
                if (layout[0][i]) mines.set(i);
            });
        }

        void load(const Position::State &position, const DynamicBitset &knownMines) {
            initialize(position.board.cells.rows(), position.board.cells.cols(), &position);
            mines = knownMines;
        }

        // 共用零区的中心在该零区展开后可互达，已揭中心都有免费起点。
        bool linked(int a, int b) const {
            const Chord &from = chords[a];
            if (!(from.seeds & chords[b].seeds)) return false;
            for (int id : from.units()) {
                if ((items[id].kind == Kind::Zero || id == cells) &&
                    chords[b].contains(id))
                    return true;
            }
            return false;
        }
    };

    // cost 按“到此为止，余下全单开”计。每个尚可连接的组占一行，
    // 行内标记后续能接入的中心和零区。前两行分别是未覆盖数字及已付旗、所有组的并集。
    struct Entry {
        mss::size_t offset, previous;
        int cost, groups, next;
        bool selected;
    };

    struct Layer {
        vector<Entry> entries;
        vector<unsigned long long> data;

        void clear() {
            entries.clear();
            data.clear();
        }
    };

    struct Search {
        Layer layers[2], saved;
        vector<Branch> stack;
        vector<Word> buffer;
        vector<int> buckets;
    };

    Graph graph;
    Sequence sequence;
    Search search;
    vector<Choice> history;
    vector<int> ids;
    DynamicBitset chosen, flags;

    void clear() {
        std::destroy_at(this);
        std::construct_at(this);
    }
};

MSS_NOINLINE Dom::Workspace &Dom::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

template <class Graph>
void Dom::buildGraph(Graph &graph, const Position::State *position) {
    graph.items.resize((mss::size_t)graph.cells + 1);
    std::fill_n(graph.items.data, graph.items.size, Workspace::Item{});
    graph.candidates = graph.frontier.hidden;
    graph.candidates.andNot(graph.mines);
    graph.zeros = graph.candidates;
    graph.mines.forEachSetBit([&](int i) {
        if (!position || !position->usedFlags.test(i)) graph.items[i].kind = Workspace::Kind::Flag;
        for (int n : graph.neighbors.adjacent(i)) graph.zeros.reset(n);
    });
    graph.candidates.andNot(graph.zeros);
    graph.candidates.forEachSetBit([&](int c) { graph.items[c].kind = Workspace::Kind::Number; });

    // 展开零区的同时移除边界数字的单开费用。仅零格共用同一个计费项。
    graph.zeroId.resize(graph.cells);
    std::iota(graph.zeroId.data, graph.zeroId.data + graph.cells, 0);
    graph.zeros.forEachSetBit([&](int start) {
        if (graph.zeroId[start] != start) return;
        graph.items[start].kind = Workspace::Kind::Zero;
        graph.queue.clear();
        graph.queue.push_back(start);
        for (int j = 0; j < graph.queue.size; ++j)
            for (int n : graph.neighbors.adjacent(graph.queue[j])) {
                if (!graph.zeros.test(n))
                    graph.items[n].kind = Workspace::Kind::None;
                else if (graph.zeroId[n] == n && n != start) {
                    graph.zeroId[n] = start;
                    graph.queue.push_back(n);
                }
            }
    });
    connect(graph);
}

template <class Graph>
void Dom::connect(Graph &graph) {
    graph.items[graph.cells].kind = Workspace::Kind::Anchor;
    graph.candidates |= graph.frontier.centers;

    graph.queue.clear();
    graph.chords.resize(graph.cells);
    // 同一中心的数字和旗只能接触其周围 5×5 内的中心，行列各取低三位在此范围无冲突。
    for (int r = 0, i = 0; r < graph.neighbors.rows(); ++r)
        for (int col = 0; col < graph.neighbors.cols(); ++col) graph.chords[i++].bit = 1ULL << ((r & 7) * 8 + (col & 7));
    graph.candidates.forEachSetBit([&](int c) {
        Workspace::Chord &chord = graph.chords[c];
        chord.size = chord.degree = 0;
        chord.numbers = chord.flags = chord.seeds = 0;
        chord.queued = true;
        graph.queue.push_back(c);
        auto attach = [&](int id) {
            Workspace::Item &item = graph.items[id];
            if (item.kind == Workspace::Kind::None || (item.kind == Workspace::Kind::Zero && chord.contains(id))) return;
            chord.items[chord.size++] = id;
            ++item.count;
            item.contacts |= chord.bit;
            if (item.kind == Workspace::Kind::Flag)
                chord.flags |= graph.chords[id].bit;
            else if (item.kind == Workspace::Kind::Number)
                chord.numbers |= graph.chords[id].bit;
            else
                chord.seeds |= 1ULL << (id % 64);
        };
        if (graph.frontier.centers.test(c)) attach(graph.cells);
        else attach(c);
        for (int n : graph.neighbors.adjacent(c)) {
            if (graph.candidates.test(n)) chord.edges[chord.degree++] = n;
            attach(graph.zeroId[n]);
        }
    });
}

template <class Graph>
int Dom::partition(Graph &graph, bool reduce) {
    auto redundant = [&](int c) {
        const Workspace::Chord &from = graph.chords[c];
        // 即使所有旗都要自己付，净收益仍为正的中心无需再估计借旗。
        int gain = from.size - 2 - 2 * CountBits()(from.flags);
        unsigned long long matched = 0;
        for (int i = 0; gain <= 0 && i < from.size; ++i) {
            const Workspace::Item &flag = graph.items[from.items[i]];
            if (flag.kind != Workspace::Kind::Flag || flag.count == 1) continue;
            ++gain;
            // 其他中心若借用这面旗，也必然顺带开出配对的数字，不能把两项都算成收益。
            if (reduce && (from.numbers & ~matched))
                for (int id : from.units()) {
                    if (graph.items[id].kind != Workspace::Kind::Number || (matched & graph.chords[id].bit) ||
                        (flag.contacts & ~graph.items[id].contacts)) continue;
                    matched |= graph.chords[id].bit;
                    --gain;
                    break;
                }
        }
        // 删除 c 后，每个断开的邻组至多补一次单开。已计入的零区、起点及
        // 独立数字中心各自能抵消一次。其余邻组的代表必须两两不相连。
        if (gain <= 0) {
            int other[8], count = 0;
            for (int d : from.neighbors()) {
                if (graph.candidates.test(d) && !(from.numbers & ~matched & graph.chords[d].bit) && !graph.linked(c, d))
                    other[count++] = d;
            }
            if (gain + count <= 0) return true;
            int conflicts[8]{};
            unsigned long long covered[8]{};
            for (int i = 0; i < count; ++i) {
                const Workspace::Chord &d = graph.chords[other[i]];
                covered[i] = from.numbers & d.numbers & ~matched;
                for (int j = i + 1; j < count; ++j)
                    if (d.adjacent(other[j]) || graph.linked(other[i], other[j]))
                        conflicts[i] |= 1 << j;
            }
            auto improves = [&]<class Self>(Self &self, unsigned left, int extra, unsigned long long hits) -> bool {
                if (gain + extra > CountBits()(hits)) return true;
                while (left) {
                    if (gain + extra + CountBits()(left) <= CountBits()(hits)) break;
                    const int i = std::countr_zero(left);
                    left &= left - 1;
                    if (self(self, left & ~conflicts[i], extra + 1, hits | covered[i])) return true;
                }
                return false;
            };
            if (!improves(improves, (1u << count) - 1, 0, 0)) return true;
        }
        // 用邻接中心替换 c，须保留覆盖、启动路径，且不能多用旗。
        for (int d : from.neighbors()) {
            if (!graph.candidates.test(d)) continue;
            const Workspace::Chord &to = graph.chords[d];
            if ((from.numbers & ~to.numbers) || (to.flags & ~from.flags) || (from.seeds & ~to.seeds)) continue;
            bool covers = true;
            // 零区和起点可能跨越局部窗口，仍须逐项确认。
            if (from.seeds)
                for (int id : from.units()) {
                    if (graph.items[id].kind == Workspace::Kind::Zero || id == graph.cells)
                        covers &= to.contains(id);
                }
            for (int n : from.neighbors()) {
                if (n == d || !graph.candidates.test(n)) continue;
                if (!to.adjacent(n) && !graph.linked(d, n)) covers = false;
            }
            if (covers) return true;
        }
        return false;
    };
    auto enqueue = [&](int c) {
        if (!graph.candidates.test(c) || graph.chords[c].queued) return;
        graph.chords[c].queued = true;
        graph.queue.push_back(c);
    };
    while (graph.queue.size) {
        const int c = graph.queue[--graph.queue.size];
        graph.chords[c].queued = false;
        if (!redundant(c)) continue;
        graph.candidates.reset(c);
        const Workspace::Chord &from = graph.chords[c];
        for (int d : from.neighbors())
            enqueue(d);
        for (int id : from.units()) {
            graph.items[id].contacts &= ~from.bit;
            --graph.items[id].count;
            if (graph.items[id].kind == Workspace::Kind::Flag && (reduce || graph.items[id].count == 1))
                for (int n : graph.neighbors.adjacent(id))
                    enqueue(n);
        }
    }

    // 双击中心通过共享计费项或直接互开连成分量。已揭中心的免费起点不造成耦合。
    int fixed = 0;
    graph.members.clear();
    for (int id = 0; id < graph.cells; ++id) {
        Workspace::Item &item = graph.items[id];
        fixed += !item.count && (item.kind == Workspace::Kind::Number || item.kind == Workspace::Kind::Zero);
        item.offset = graph.members.size;
        graph.members.resize(graph.members.size + item.count);
    }
    graph.candidates.forEachSetBit([&](int c) {
        Workspace::Chord &chord = graph.chords[c];
        for (int id : chord.units()) {
            Workspace::Item &item = graph.items[id];
            if (item.kind != Workspace::Kind::Anchor) graph.members[item.offset + item.left++] = c;
        }
        int kept = 0;
        for (int d : chord.neighbors()) {
            if (graph.candidates.test(d) && !graph.linked(c, d)) chord.edges[kept++] = d;
        }
        chord.degree = kept;
    });

    // 反向邻接表既用于遍历分量，也用于分摊旗费、计算下界和选序。
    graph.parts.clear();
    graph.order.clear();
    graph.rank.resize(graph.cells);
    auto visit = [&](int c) {
        if (graph.chords[c].queued) return;
        graph.chords[c].queued = true;
        graph.order.push_back(c);
    };
    graph.candidates.forEachSetBit([&](int start) {
        if (graph.chords[start].queued) return;
        int begin = graph.order.size, singles = 0;
        visit(start);
        for (int i = begin; i < graph.order.size; ++i) {
            const Workspace::Chord &chord = graph.chords[graph.order[i]];
            for (int d : chord.neighbors()) visit(d);
            for (int id : chord.units()) {
                Workspace::Item &item = graph.items[id];
                if (!item.left) continue;
                singles += item.kind != Workspace::Kind::Flag;
                while (item.left) visit(graph.members[item.offset + --item.left]);
            }
        }
        std::sort(graph.order.data + begin, graph.order.data + graph.order.size, std::greater<int>());
        graph.parts.push_back({begin, (int)graph.order.size - begin, singles, 0, 0});
    });
    if (graph.parts.size > 1)
        std::sort(graph.parts.data, graph.parts.data + graph.parts.size, [](const Workspace::Component &a, const Workspace::Component &b) {
            return a.count < b.count;
        });
    return fixed;
}

template <class Graph, class Component>
int Dom::schedule(Graph &graph, const Component &part) {
    // 中心的格号兼作它的接触位和独立数字位。零区只占一个接触位，
    // 无论其边界有多长。最后一次使用后即可回收。
    auto intervals = [&](const int *start, int count) {
        for (int i = 0; i < count; ++i) {
            const int c = start[i];
            graph.rank[c] = i;
            graph.items[c].first = -1;
            const Workspace::Chord &chord = graph.chords[c];
            for (int id : chord.units())
                graph.items[id].first = -1;
        }
        std::fill_n(graph.delta.data, count, 0);
        auto visit = [&](int id, int i) {
            Workspace::Item &item = graph.items[id];
            if (item.first < 0) {
                item.first = item.last = i;
                ++graph.delta[i];
            } else
                ++graph.delta[item.last];
            item.last = i;
            --graph.delta[i];
        };
        for (int i = 0; i < count; ++i) {
            const int c = start[i];
            const Workspace::Chord &chord = graph.chords[c];
            int last = i;
            for (int id : chord.units())
                visit(id, i);
            for (int d : chord.neighbors()) last = std::max(last, graph.rank[d]);
            graph.delta[i] += 2;
            graph.delta[last] -= 2;
        }
    };

    // 在当前顺序的一段窗口内，优先处理能关闭最多作用域的中心。
    auto greedy = [&](int *start, int count, int window, bool reverse) {
        graph.score.resize(graph.cells);
        for (int i = 0; i < count; ++i) {
            const int c = start[i] = graph.best[reverse ? count - i - 1 : i];
            Workspace::Chord &chord = graph.chords[c];
            int value = chord.degree != 0;
            for (int id : chord.units()) {
                Workspace::Item &item = graph.items[id];
                item.left = item.count;
                value += item.count > 1;
            }
            chord.left = chord.degree + 1;
            graph.score[c] = value + chord.degree;
        }
        auto update = [&](int &left, int size, const int *list, int owner) {
            const int drop = (left == size) + (left == 2);
            if (--left && drop) {
                if (owner >= 0) graph.score[owner] -= drop;
                for (int j = 0; j < size - (owner >= 0); ++j)
                    graph.score[list[j]] -= drop;
            }
        };
        for (int i = 0; i < count; ++i) {
            int pick = i;
            for (int j = i + 1; j < std::min(i + window, count); ++j)
                if (graph.score[start[j]] < graph.score[start[pick]]) pick = j;
            const int c = start[pick];
            std::copy_backward(start + i, start + pick, start + pick + 1);
            start[i] = c;
            Workspace::Chord &chord = graph.chords[c];
            for (int id : chord.units()) {
                Workspace::Item &item = graph.items[id];
                if (item.kind != Workspace::Kind::Anchor) update(item.left, item.count, graph.members.data + item.offset, -1);
            }
            // 已处理的中心不再计入相邻候选的剩余度数。
            update(chord.left, chord.degree + 1, chord.edges, c);
            for (int d : chord.neighbors()) {
                --graph.score[d];
                Workspace::Chord &near = graph.chords[d];
                update(near.left, near.degree + 1, near.edges, d);
            }
        }
    };
    const int count = part.count, cols = graph.neighbors.cols();
    int *start = graph.order.data + part.first;
    graph.items[graph.cells].slot = -1;
    graph.best.resize(count);
    graph.delta.resize(count);
    // 先比较行列扫描，再按窗口重排。优先压低峰值，同时避免长时间维持宽前沿。
    double minimum = 0;
    bool current = false;
    for (int direction = 0; direction < 8; ++direction) {
        if (direction == 1) std::reverse(start, start + count);
        if (direction >= 4)
            greedy(start, count, direction < 6 ? 12 : 24, direction % 2);
        else if (direction >= 2) {
            for (int i = 0; i < count; ++i) {
                const int c = start[i];
                graph.rank[c] = (direction == 2 ? c % cols : cols - 1 - c % cols) * graph.neighbors.rows() + c / cols;
            }
            std::sort(start, start + count, [&](int a, int b) { return graph.rank[a] < graph.rank[b]; });
        }
        intervals(start, count);
        int width = 0, peak = 0;
        double work = 0;
        for (int i = 0; i < count; ++i) {
            width += graph.delta[i];
            peak = std::max(peak, width);
            work += (double)width * width * width;
        }
        work += (double)peak * peak * peak * count / 3.0;
        current = !direction || work < minimum;
        if (peak <= 16) break; // 前沿已窄时，继续试序的代价通常高于节省的转移。
        if (current) {
            minimum = work;
            std::copy_n(start, count, graph.best.data);
        }
    }
    if (!current) {
        std::copy_n(graph.best.data, count, start);
        intervals(start, count);
    }
    graph.available.clear();
    int slots = 0;
    auto assign = [&](int id) {
        Workspace::Item &item = graph.items[id];
        if (item.slot < 0) item.slot = graph.available.size ? graph.available[--graph.available.size] : slots++;
    };
    for (int i = 0; i < count; ++i) {
        const int c = start[i];
        const Workspace::Chord &chord = graph.chords[c];
        for (int id : chord.units())
            assign(id);
        for (int d : chord.neighbors()) {
            if (graph.rank[d] > i) assign(d);
        }
        for (int id : chord.units()) {
            const Workspace::Item &item = graph.items[id];
            if (item.last == i) graph.available.push_back(item.slot);
        }
        if (graph.items[c].kind == Workspace::Kind::None && graph.items[c].slot >= 0) graph.available.push_back(graph.items[c].slot);
    }
    return (slots + 63) / 64;
}

template <Dom::Trace trace, class Graph, class Sequence, class Process>
bool Dom::components(Graph &graph, Sequence &sequence, int budget, Ratio gate,
                     BatchResult &value, std::uint64_t &left, Process process) {
    using Masks = Workspace::Masks;
    vector<Masks> &masks = sequence.masks;
    vector<Workspace::Cost> &costs = sequence.costs;
    // 把每面旗的一击平分给能用它的中心。对每个独立数字分配权重，
    // 保证单开最多分一击，每个中心覆盖的权重不超过双击和分摊的旗费。
    // 840 可被 1 到 8 整除。无免费起点的分量至少还有一次启动单开。
    constexpr int scale = 840;
    auto lowerBound = [&](Workspace::Component &part) {
        bool anchored = false;
        const int end = part.first + part.count;
        for (int i = part.first; i < end; ++i) {
            Workspace::Chord &chord = graph.chords[graph.order[i]];
            chord.capacity = scale;
            for (int id : chord.units()) {
                if (graph.items[id].kind == Workspace::Kind::Flag) chord.capacity += scale / graph.items[id].count;
                if (id == graph.cells) anchored = true;
            }
        }
        long long sum = 0;
        for (int i = part.first; i < end; ++i) {
            const Workspace::Chord &chord = graph.chords[graph.order[i]];
            for (int id : chord.units()) {
                Workspace::Item &unit = graph.items[id];
                if (unit.kind != Workspace::Kind::Number || unit.first >= 0) continue;
                unit.first = i;
                int weight = scale;
                const int *list = graph.members.data + unit.offset;
                for (int k = 0; k < unit.count; ++k)
                    weight = std::min(weight, graph.chords[list[k]].capacity);
                for (int k = 0; k < unit.count; ++k)
                    graph.chords[list[k]].capacity -= weight;
                unit.weight = weight;
                sum += weight;
            }
        }
        part.weight = sum;
        part.lower = std::min(part.singles, (int)((sum + scale - 1) / scale) + !anchored);
    };

    auto compileMasks = [&](const Workspace::Component &part, int width, int limit) {
        const mss::size_t first = masks.size, begin = costs.size;
        if (!masks.resize(first + (mss::size_t)width * part.count, left) || !costs.resize(costs.size + part.count, left)) return false;
        long long weight = part.weight;
        int sharedFlags = 0;
        for (int i = 0; i < part.count; ++i) {
            const mss::size_t index = first + (mss::size_t)i * width;
            Masks *current = masks.data + index;
            int singles = 0;
            const int c = graph.order[part.first + i];
            const Workspace::Chord &chord = graph.chords[c];
            for (int w = 0; w < width; ++w) {
                Masks &m = current[w];
                const unsigned long long active = i ? current[w - width].active & ~current[w - width].close : 0;
                m = {};
                m.active = active;
            }
            auto set = [&](int id, unsigned long long Masks::*field) {
                const int slot = graph.items[id].slot;
                current[slot / 64].*field |= 1ULL << (slot % 64);
            };
            if (graph.items[c].slot >= 0) set(c, &Masks::center);
            for (int d : chord.neighbors()) {
                if (graph.rank[d] > i) set(d, &Masks::neighbors);
            }
            for (int id : chord.units()) {
                const Workspace::Item &item = graph.items[id];
                if (item.last == i) set(id, &Masks::close);
                if (item.kind == Workspace::Kind::Flag) {
                    set(id, &Masks::flags);
                    sharedFlags += (item.first == i) - (item.last == i);
                } else if (item.kind == Workspace::Kind::Number) {
                    set(id, &Masks::numbers);
                    if (item.first == i) {
                        set(id, &Masks::active);
                        set(id, &Masks::fresh);
                        weight -= item.weight;
                        ++singles;
                    }
                } else {
                    set(id, &Masks::seeds);
                    if (item.first == i) {
                        set(id, &Masks::newSeeds);
                        if (id != graph.cells) ++singles;
                    }
                }
            }
            // 新遇到的独立数字和零区在这一层记账。后续数字至少需付其剩余权重减去已付旗费。
            const int unpaid = std::max(0, (int)((weight + scale - 1) / scale) - sharedFlags);
            costs[begin + i] = {singles, limit - unpaid};
        }
        return true;
    };

    // 划分连通分量后，以剩余分量的下界给当前分量留出预算。
    // 立即求解时计入实际击数，延后求解时先预留该分量的下界。
    const int fixed = partition(graph, trace == Trace::None);
    value = {fixed, fixed, false};
    if (budget < 0) budget = graph.cells;
    int floor = fixed;
    for (int i = 0; i < graph.parts.size; ++i) {
        Workspace::Component &part = graph.parts[i];
        value.threeBV += part.singles;
        lowerBound(part);
        floor += part.lower;
        if (floor > budget) return true;
    }
    if (gate.numerator) budget = Scoring().budget(value.threeBV, gate);
    if (floor > budget) return true;
    value.dom = floor;
    for (int i = 0; i < graph.parts.size; ++i) {
        const Workspace::Component &part = graph.parts[i];
        if (trace == Trace::None && part.lower == part.singles) continue;
        const int limit = std::min(part.singles, budget - value.dom + part.lower);
        const int width = schedule(graph, part);
        const mss::size_t first = masks.size, cost = costs.size;
        if (!compileMasks(part, width, limit) || !process(first, cost, width, part)) return false;
    }
    value.qualified = true;
    return true;
}

// 从分叉层开始，只有本段内可证明的剪枝才适用于所有后继。
template <Dom::Trace trace, bool Cancellable, class Sequence, class Branch, class Search, class Record>
bool Dom::runMasks(Cancellation *task, const Sequence &sequence, const Branch &branch, int end,
                   Search &search, Record record, std::uint64_t &left) {
    using Word = FrontierRule::Word;
    using Masks = Workspace::Masks;
    const Workspace::Path &path = sequence.paths[branch.first];
    const int words = path.width;
    vector<int> &buckets = search.buckets;
    vector<Word> &buffer = search.buffer;
    if (!branch.depth) {
        Workspace::Layer &root = search.layers[0];
        root.clear();
        if (!root.data.resize(2 * words, left) || !root.entries.push_back({0, 0, 0, 0, -1, false}, left)) return false;
        std::fill_n(root.data.data, root.data.size, 0);
    }
    for (int i = branch.depth; i < end; ++i) {
        if constexpr (Cancellable)
            if (i && !(i & 255) && !task->running()) return false;
        const int lookahead = trace == Trace::None ? end - i : 0;
        const Masks *masks = sequence.masks.data + path.first + (mss::size_t)i * words;
        Workspace::Cost step = sequence.costs[path.cost + i];
        for (mss::size_t j = branch.first + 1; j < branch.end; ++j)
            step.limit = std::max(step.limit, sequence.costs[sequence.paths[j].cost + i].limit);

        const bool resume = i && i == branch.depth;
        const Workspace::Layer &input = resume ? search.saved : search.layers[i & 1];
        const mss::size_t start = resume ? branch.entries : 0;
        const Workspace::Entry *entries = input.entries.data + start;
        const mss::size_t size = input.entries.size - start;
        const Word *source = input.data.data + (resume ? branch.data : 0);
        Workspace::Layer &to = search.layers[1 - (i & 1)];
        const unsigned long long capacity = std::bit_ceil(2ULL * size);
        const Workspace::Entry &last = entries[size - 1];
        const mss::size_t used = last.offset + (mss::size_t)(last.groups + 2) * words;
        const mss::size_t capacityWords = 2 * used + 10LL * size * words;
        if (capacity > (unsigned long long)std::numeric_limits<int>::max() || (words > 1 && !buffer.resize(words, left)) ||
            !buckets.resize(capacity, left) || !to.entries.resize(2LL * size, left) || !to.data.resize(capacityWords, left))
            return false;
        to.clear();
        std::fill_n(buckets.data, buckets.size, -1);
        FrontierRule rule;
        FrontierRule::Charge initial{};
        for (int w = 0; w < words; ++w) {
            const Masks &m = masks[w];
            initial.delta -= CountBits()(m.newSeeds | m.numbers);
            initial.newGroups += CountBits()(m.newSeeds & ~m.close);
        }
        // 后续每次支付一面旗时都能覆盖某数字，或覆盖一个数字时都必须支付某面旗。
        Word chargeMask = 0, lossMask = 0, paying = 0, paid = 0;
        if (words == 1 && lookahead > 1 && masks->flags && masks->numbers) {
            const Word digits = masks->numbers & ~masks->close;
            const Word flags = masks->flags & ~masks->close;
            auto forced = [&](Word chosen, Word other) {
                Word scope = chosen | other;
                for (int j = 1; other && j < lookahead; ++j) {
                    const Masks &next = masks[j];
                    const Word touches = scope & (next.flags | next.numbers);
                    if (touches & chosen) other &= touches;
                    if (chosen & next.close) return other;
                    scope &= ~next.close;
                }
                return 0ULL;
            };
            for (Word f = flags; f; f &= f - 1)
                if ((chargeMask = forced(f & -f, digits & ~(masks->center | masks->neighbors)))) {
                    paying = f & -f;
                    break;
                }
            for (Word n = digits & ~masks->center; n; n &= n - 1)
                if ((lossMask = forced(n & -n, flags))) {
                    paid = n & -n;
                    break;
                }
        }
        auto expand = [&]<class Width>(Width width) {
            Word local = 0;
            Word *merged = width == 1 ? &local : buffer.data;
            auto insert = [&](Workspace::Layer &layer, Workspace::Entry entry) {
                unsigned long long *data = layer.data.data + entry.offset;
                Word key = 0;
                for (int w = 0; w < width; ++w) key ^= std::rotl(data[width + w], (w * 13) % 64);
                key ^= key >> 32;
                int *head = &buckets[(key * 11400714819323198485ULL >> 32) & (buckets.size - 1)];
                int *link = head;
                while (*link != -1) {
                    Workspace::Entry &other = layer.entries[*link];
                    const unsigned long long *old = layer.data.data + other.offset;
                    if (std::memcmp(data + width, old + width, width * sizeof(*data))) {
                        link = &other.next;
                        continue;
                    }
                    const int gap = entry.cost - other.cost;
                    int forward = gap, reverse = -gap;
                    for (int w = 0; w < width; ++w) {
                        const Word difference = data[w] ^ old[w];
                        forward -= CountBits()(difference & data[w]);
                        reverse -= CountBits()(difference & old[w]);
                    }
                    const int extra = entry.groups - other.groups;
                    if (forward >= std::max(0, extra) && rule.dominates(width, old, data, other.groups, entry.groups, forward)) return;
                    if (reverse >= std::max(0, -extra) && rule.dominates(width, data, old, entry.groups, other.groups, reverse)) {
                        other.cost = -1;
                        *link = other.next;
                    } else
                        link = &other.next;
                }
                entry.next = *head;
                *head = (int)layer.entries.size;
                layer.entries.data[layer.entries.size++] = entry;
                layer.data.size = entry.offset + (entry.groups + 2) * width;
            };
            for (mss::size_t index = 0; index < size; ++index) {
                if constexpr (Cancellable)
                    if (index && !(index & 1023) && !task->running()) return false;
                const Workspace::Entry &entry = entries[index];
                if (entry.cost < 0) continue;
                const Word *old = source + entry.offset;
                FrontierRule::Charge charge = initial;
                auto contact = [&](int w) {
                    const Masks &m = masks[w];
                    return FrontierRule::Contact{m.center | m.seeds, m.center | m.close, m.newSeeds & ~m.close,
                                                 m.neighbors, m.numbers & (old[w] | m.fresh)};
                };
                for (int w = 0; w < width; ++w) {
                    const Masks &m = masks[w];
                    const Word newFlags = m.flags & ~old[w], gain = contact(w).gain;
                    charge.delta += CountBits()(newFlags | (m.numbers & ~gain));
                    charge.shared += CountBits()(newFlags & ~m.close);
                    charge.overlap += CountBits()(gain & ~m.close);
                    charge.centerGain |= (gain & m.center & ~m.close) != 0;
                }
                if (width == 1 && (chargeMask || lossMask)) {
                    const Word unresolved = old[0] | masks->fresh;
                    charge.shared -= (chargeMask & unresolved) && !(paying & old[0]);
                    charge.overlap -= (lossMask & ~old[0]) && (paid & unresolved);
                }
                auto save = [&](Word *&rows, int cost, int count, bool select, FrontierRule::Bound) {
                    Word *out = rows - 2 * width;
                    int refund = 0;
                    for (int w = 0; w < width; ++w) {
                        const Masks &m = masks[w];
                        Word good = old[w] | m.fresh;
                        if (select) good = (good | m.flags) & ~m.numbers;
                        out[w] = good & ~m.close;
                        out[width + w] = (old[width + w] & ~contact(w).close) | (select ? merged[w] : contact(w).seeds);
                        if (cost > step.limit) refund += CountBits()(out[w] & m.active);
                    }
                    if (cost - count - refund <= step.limit)
                        insert(to, {to.data.size, entry.previous, cost, count, -1, select});
                    rows = to.data.data + to.data.size + 2 * width;
                    return true;
                };
                rule.visit(width, old + 2 * width, entry.groups, entry.cost + step.singles, merged, to.data.data + to.data.size + 2 * width,
                           true, true, charge, contact, save);
            }
            return true;
        };
        if (words == 1 ? !expand(std::integral_constant<int, 1>{}) : !expand(words)) return false;
        if (!to.entries.size) {
            search.layers[end & 1].clear();
            return true;
        }
        if constexpr (trace != Trace::None) record(i, to.entries);
    }
    return true;
}

// 按分量的转移序列排序，连续的相同前缀只推进一次。
template <bool Cancellable, class Sequence, class Search>
bool Dom::runBatch(Cancellation *task, Sequence &sequence, Search &search, span<BatchResult> results, std::uint64_t &left) {
    using Masks = Workspace::Masks;
    const vector<Masks> &masks = sequence.masks;
    vector<Workspace::Path> &paths = sequence.paths;
    Workspace::Layer &saved = search.saved;
    vector<Workspace::Branch> &stack = search.stack;
    static_assert(std::has_unique_object_representations_v<Masks>);
    if (!paths.size) return true;
    // 按转移序列的字典序排列。同一段的首尾相同，整段此处就相同。
    std::sort(paths.data, paths.data + paths.size, [&](const Workspace::Path &a, const Workspace::Path &b) {
        if (a.width != b.width) return a.width < b.width;
        const int diff = std::memcmp(masks.data + a.first, masks.data + b.first, sizeof(Masks) * a.width * std::min(a.count, b.count));
        return diff ? diff < 0 : a.count < b.count;
    });
    saved.clear();
    stack.clear();
    if (!stack.push_back({0, paths.size, 0, 0, 0}, left)) return false;
    unsigned branches = 0;
    while (stack.size) {
        Workspace::Branch &b = stack[stack.size - 1];
        if (b.first == b.end) {
            saved.entries.size = b.entries;
            saved.data.size = b.data;
            --stack.size;
            continue;
        }
        if constexpr (Cancellable)
            if (!(++branches & 255) && !task->running()) return false;
        mss::size_t at = b.first;
        const Workspace::Path &a = paths[at];
        const int width = a.width;
        const Masks *start = masks.data + a.first;
        auto same = [&](const Workspace::Path &p, int i) {
            const mss::size_t k = (mss::size_t)i * width;
            return !std::memcmp(start + k, masks.data + p.first + k, sizeof(Masks) * width);
        };
        ++b.first;
        while (b.first < b.end && paths[b.first].width == width && same(paths[b.first], b.depth)) ++b.first;
        const Workspace::Path &last = paths[b.first - 1];
        int common = a.count;
        if (at + 1 < b.first) {
            common = b.depth + 1;
            while (common < a.count && common < last.count && same(last, common)) ++common;
        }
        const Workspace::Branch shared{at, b.first, b.entries, b.data, b.depth};
        if (!runMasks<Trace::None, Cancellable>(task, sequence, shared, common, search, nullptr, left)) return false;
        const Workspace::Layer *from = search.layers + (common & 1);
        if (!from->entries.size) {
            for (; at < b.first; ++at) results[paths[at].layout].qualified = false;
            continue;
        }
        const int cost = from->entries[from->entries.size - 1].cost;
        while (at < b.first && paths[at].count == common) {
            const Workspace::Path &path = paths[at++];
            results[path.layout].dom += cost - path.lower;
        }
        if (at == b.first) continue;
        // 只保存分叉层，子树算完即可收回。池中各条记录的偏移始终相对于该层。
        const mss::size_t e = saved.entries.size, d = saved.data.size;
        if (!saved.entries.resize(e + from->entries.size, left) || !saved.data.resize(d + from->data.size, left)) return false;
        std::copy_n(from->entries.data, from->entries.size, saved.entries.data + e);
        std::copy_n(from->data.data, from->data.size, saved.data.data + d);
        if (!stack.push_back({at, b.first, e, d, common}, left)) return false;
    }
    return true;
}

template <Dom::Trace trace, class Graph>
int Dom::solve(Graph &graph, int budget, DynamicBitset &chosen) {
    Workspace &workspace = getWorkspace();
    Workspace::Sequence &sequence = workspace.sequence;
    Workspace::Search &search = workspace.search;
    vector<Workspace::Choice> &history = workspace.history;
    if constexpr (trace != Trace::None) {
        chosen.resize(graph.cells);
        chosen.clear();
    }
    BatchResult value;
    const bool ok = Cancellation::Check().dispatch([&]<bool Cancellable>(Cancellation *task) {
        std::uint64_t left = ~0ULL;
        sequence.clear();
        auto component = [&](mss::size_t first, mss::size_t cost, int width, const Workspace::Component &part) {
            sequence.paths.push_back({first, cost, 0, width, part.count, part.lower});
            if constexpr (trace == Trace::All) history.clear();
            auto record = [&](int i, vector<Workspace::Entry> &entries) {
                const int c = graph.order[part.first + i];
                for (int j = 0; j < entries.size; ++j) {
                    Workspace::Entry &entry = entries[j];
                    if (entry.cost < 0 || !entry.selected) continue;
                    if constexpr (trace == Trace::First) {
                        // 已揭中心按格号逆序出栈，未揭中心按格号顺序启动。各路径只保留最先执行的中心。
                        const int last = (int)entry.previous - 1;
                        if (last < 0 || (graph.frontier.hidden.test(c)
                                             ? graph.frontier.hidden.test(last) && c < last
                                             : graph.frontier.hidden.test(last) || c > last))
                            entry.previous = c + 1;
                    } else {
                        history.push_back({c, entry.previous});
                        entry.previous = history.size;
                    }
                }
            };
            if (!runMasks<trace, Cancellable>(task, sequence, Workspace::Branch{0, 1, 0, 0, 0}, part.count, search, record, left))
                return false;
            const vector<Workspace::Entry> &entries = search.layers[part.count & 1].entries;
            if (!entries.size) return false;
            const Workspace::Entry &bestEntry = entries[entries.size - 1];
            if constexpr (trace == Trace::First) {
                if (bestEntry.previous) chosen.set(bestEntry.previous - 1);
            } else if constexpr (trace != Trace::None)
                for (mss::size_t id = bestEntry.previous; id; id = history[id - 1].previous)
                    chosen.set(history[id - 1].center);
            value.dom += bestEntry.cost - part.lower;
            sequence.clear();
            return true;
        };
        return components<trace>(graph, sequence, budget, Ratio(0, 1), value, left, component);
    });
    return ok && value.qualified ? value.dom : -1;
}

template <Dom::Trace trace, class Graph>
Move Dom::replay(Graph &graph, DynamicBitset &chosen, const Position::State *position, vector<Move> *moves) {
    Workspace &workspace = getWorkspace();
    DynamicBitset &flags = workspace.flags;
    ClickPlans plans;
    DynamicBitset &hidden = graph.frontier.hidden;
    if (position) flags = position->flags;
    else {
        flags.resize(graph.cells);
        flags.clear();
    }
    graph.order.clear();
    graph.queue.clear();
    chosen.forEachSetBit([&](int c) {
        if (!hidden.test(c)) graph.order.push_back(c);
    });
    auto reveal = [&](int cell) {
        if (!hidden.test(cell) || graph.mines.test(cell)) return;
        hidden.reset(cell);
        flags.reset(cell);
        if (chosen.test(cell)) graph.order.push_back(cell);
        if (graph.zeros.test(cell)) {
            graph.queue.push_back(cell);
            graph.zeros.reset(cell);
        }
    };
    for (;;) {
        if (graph.order.size) {
            const int c = graph.order[--graph.order.size];
            chosen.reset(c);
            const span<const int> near = graph.neighbors.adjacent(c);
            int target = 0;
            bool opens = false;
            for (int i = 0; i < near.size; ++i) {
                if (graph.mines.test(near[i])) target |= 1 << i;
                else if (hidden.test(near[i])) opens = true;
            }
            if (!opens) continue;
            graph.frontier.centers.set(c);
            const ClickPlans::Plan plan = plans.chord(graph.neighbors, graph.frontier, flags, c, (std::uint8_t)target);
            if constexpr (trace == Trace::First) return plan.move;
            moves->push_back(plan.move);
            for (int i = 0; i < near.size; ++i) {
                if (plan.move.addFlags & (1 << i)) flags.set(near[i]);
                if (plan.opened & (1 << i)) reveal(near[i]);
            }
        } else {
            int seed;
            if (chosen.any()) {
                seed = chosen.firstSetBit();
                for (int n : graph.neighbors.adjacent(seed))
                    if (graph.zeros.test(n)) {
                        seed = n;
                        break;
                    }
            } else if (graph.zeros.any()) {
                seed = graph.zeros.firstSetBit();
            } else {
                hidden.andNot(graph.mines);
                if (!hidden.any()) return {};
                seed = hidden.firstSetBit();
            }
            const Move move = plans.open(seed).move;
            if constexpr (trace == Trace::First) return move;
            moves->push_back(move);
            reveal(seed);
        }
        for (int i = 0; i < graph.queue.size; ++i)
            for (int n : graph.neighbors.adjacent(graph.queue[i])) reveal(n);
        graph.queue.clear();
    }
}

int Dom::minimum(const Grid<char> &mines) { return minimum(mines, -1); }

int Dom::minimum(const Grid<char> &mines, const Position::State &position) { return minimum(mines, position, -1); }

int Dom::minimum(const Grid<char> &mines, int budget) {
    Workspace &workspace = getWorkspace();
    Workspace::Graph &graph = workspace.graph;
    graph.load(mines, nullptr);
    buildGraph(graph, nullptr);
    DynamicBitset &chosen = workspace.chosen;
    return solve<Trace::None>(graph, budget, chosen);
}

int Dom::minimum(int rows, int cols, span<const std::uint64_t> mines, span<const std::uint64_t> isolated,
                 span<const std::uint64_t> openings, int budget) {
    Workspace &workspace = getWorkspace();
    Workspace::Graph &graph = workspace.graph;
    DynamicBitset &chosen = workspace.chosen;
    graph.initialize(rows, cols, nullptr);
    const int cells = graph.cells, stride = (cells - 1) / 64 + 1;
    assert_(mines.size == stride && isolated.size == stride && openings.size % stride == 0, "空盘位图长度错误");
    const std::uint64_t tail = ~std::uint64_t{} >> ((-cells) & 63);
    graph.items.resize((mss::size_t)cells + 1);
    std::fill_n(graph.items.data, graph.items.size, Workspace::Item{});
    graph.zeroId.resize(cells);
    std::iota(graph.zeroId.data, graph.zeroId.data + cells, 0);
    graph.candidates = graph.frontier.hidden;
    for (int i = 0; i < stride; ++i) {
        const std::uint64_t mask = i + 1 == stride ? tail : ~std::uint64_t{};
        for (std::uint64_t bits = mines[i] & mask; bits; bits &= bits - 1) {
            const int cell = 64 * i + std::countr_zero(bits);
            graph.items[cell].kind = Workspace::Kind::Flag;
            graph.candidates.reset(cell);
        }
        for (std::uint64_t bits = isolated[i] & mask; bits; bits &= bits - 1)
            graph.items[64 * i + std::countr_zero(bits)].kind = Workspace::Kind::Number;
    }
    // 边界数字可用作双击中心，但没有单开费用。每个零区仅向最小格号计费。
    for (mss::size_t start = 0; start < openings.size; start += stride) {
        int i = 0;
        while (i + 1 < stride && !openings[start + i]) ++i;
        assert_(openings[start + i] & (i + 1 == stride ? tail : ~std::uint64_t{}), "零区位图中没有零格");
        const int first = i * 64 + std::countr_zero(openings[start + i]);
        graph.items[first].kind = Workspace::Kind::Zero;
        for (; i < stride; ++i) {
            std::uint64_t bits = openings[start + i];
            if (i + 1 == stride) bits &= tail;
            for (; bits; bits &= bits - 1) {
                const int cell = i * 64 + std::countr_zero(bits);
                graph.zeroId[cell] = first;
                graph.candidates.reset(cell);
            }
        }
    }
    connect(graph);
    return solve<Trace::None>(graph, budget, chosen);
}

int Dom::minimum(const Grid<char> &mines, const Position::State &position, int budget) {
    const int paid = position.clicks();
    if (budget >= 0 && paid > budget) return -1;
    Workspace &workspace = getWorkspace();
    Workspace::Graph &graph = workspace.graph;
    graph.load(mines, &position);
    buildGraph(graph, &position);
    DynamicBitset &chosen = workspace.chosen;
    const int cost = solve<Trace::None>(graph, budget < 0 ? -1 : budget - paid, chosen);
    return cost < 0 ? -1 : paid + cost;
}

int Dom::plan(const Grid<char> &mines, vector<Move> &moves) { return plan(mines, -1, moves); }

int Dom::plan(const Grid<char> &mines, int budget, vector<Move> &moves) {
    moves.clear();
    Workspace &workspace = getWorkspace();
    Workspace::Graph &graph = workspace.graph;
    graph.load(mines, nullptr);
    buildGraph(graph, nullptr);
    DynamicBitset &chosen = workspace.chosen;
    const int cost = solve<Trace::All>(graph, budget, chosen);
    if (cost < 0) return -1;
    replay<Trace::All>(graph, chosen, nullptr, &moves);
    return cost;
}

Move Dom::first(const Position::State &position, const DynamicBitset &mines, int minimum) {
    Workspace &workspace = getWorkspace();
    Workspace::Graph &graph = workspace.graph;
    graph.load(position, mines);
    buildGraph(graph, &position);
    DynamicBitset &chosen = workspace.chosen;
    if (solve<Trace::First>(graph, minimum - position.clicks(), chosen) < 0) return {};
    return replay<Trace::First>(graph, chosen, &position, nullptr);
}

void Dom::plan(const Position::State &position, const DynamicBitset &island, const DynamicBitset &mines, vector<Move> &moves) {
    moves.clear();
    Workspace &workspace = getWorkspace();
    Workspace::Graph &graph = workspace.graph;
    graph.load(position, mines);
    assert_(island.size() == graph.cells && mines.size() == graph.cells, "孤岛位集与盘面尺寸不同");
    island.forEachSetBit([&](int cell) {
        assert_(graph.frontier.hidden.test(cell), "孤岛只能包含未揭格");
        if (mines.test(cell)) return;
        for (int n : graph.neighbors.adjacent(cell))
            assert_(!graph.frontier.hidden.test(n) || island.test(n), "孤岛与岛外未揭格相邻");
    });
    for (int i = 0; i < graph.cells; ++i) {
        if (!graph.frontier.centers.test(i)) continue;
        for (int n : graph.neighbors.adjacent(i))
            if (graph.frontier.hidden.test(n) && !island.test(n)) {
                graph.frontier.centers.reset(i);
                break;
            }
    }
    graph.frontier.hidden &= island;
    buildGraph(graph, &position);
    DynamicBitset &chosen = workspace.chosen;
    if (solve<Trace::All>(graph, -1, chosen) < 0) return;
    replay<Trace::All>(graph, chosen, &position, &moves);
}

Dom::Status Dom::filterBatch(int rows, int cols, span<const std::uint64_t> words, Ratio gate,
                             std::uint64_t left, span<BatchResult> costs) {
    assert_(gate.denominator > 0 && gate.numerator >= 0, "联合筛选门槛须为有限非负数");
    assert_(rows > 0 && cols > 0 && rows <= std::numeric_limits<int>::max() / cols, "批量筛选盘面尺寸无效");
    const int cells = rows * cols, stride = (cells - 1) / 64 + 1;
    assert_(costs.size >= 0 && words.size == 1LL * stride * costs.size, "雷图批长度与输出盘数不匹配");
    if (!costs.size) return Status::Ok;
    assert_(words.data && costs.data, "非空雷图批须提供输入和输出缓冲区");
    Workspace &workspace = getWorkspace();
    workspace.clear();
    Workspace::Graph &graph = workspace.graph;
    Workspace::Sequence &sequence = workspace.sequence;
    Workspace::Search &search = workspace.search;
    vector<int> &ids = workspace.ids;

    Cancellation::Check check;
    const bool ok = check.dispatch([&]<bool Cancellable>(Cancellation *task) {
        int mines = 0;
        for (int i = 0; i < costs.size; ++i) {
            if constexpr (Cancellable)
                if (!(i & 1023) && !task->running()) return false;
            const std::uint64_t *layout = words.data + (mss::size_t)i * stride;
            assert_(!(cells % 64) || !(layout[stride - 1] >> (cells % 64)), "雷图末字空位须为零");
            int count = 0;
            for (int j = 0; j < stride; ++j) count += std::popcount(layout[j]);
            assert_(!i || count == mines, "同批雷图的雷数须一致");
            mines = count;
        }
        if (!graph.reserve(rows, cols, left)) return false;
        if (!ids.resize(costs.size, left)) return false;
        for (int i = 0; i < ids.size; ++i) ids[i] = i;
        auto location = [&](int i) { return words.data + (mss::size_t)i * stride; };
        auto compare = [&](int a, int b) { return std::memcmp(location(a), location(b), stride * sizeof(*words.data)); };
        std::sort(ids.data, ids.data + ids.size, [&](int a, int b) { return compare(a, b) < 0; });
        for (int k = 0; k < ids.size; ++k) {
            if constexpr (Cancellable)
                if (!(k & 31) && !task->running()) return false;
            const int id = ids[k];
            if (k && !compare(id, ids[k - 1])) continue;
            const std::uint64_t *layout = location(id);
            graph.mines.clear();
            for (int w = 0; w < stride; ++w)
                for (std::uint64_t bits = layout[w]; bits; bits &= bits - 1) graph.mines.set(w * 64 + std::countr_zero(bits));
            buildGraph(graph, nullptr);
            auto enqueue = [&](mss::size_t first, mss::size_t cost, int width, const Workspace::Component &part) {
                return sequence.paths.push_back({first, cost, id, width, part.count, part.lower}, left);
            };
            if (!components<Trace::None>(graph, sequence, cells, gate, costs[id], left, enqueue)) return false;
        }
        if (!runBatch<Cancellable>(task, sequence, search, costs, left)) return false;
        for (int k = 0; k < ids.size; ++k) {
            if constexpr (Cancellable)
                if (!(k & 1023) && !task->running()) return false;
            BatchResult &item = costs[ids[k]];
            if (k && !compare(ids[k], ids[k - 1]))
                item = costs[ids[k - 1]];
            else
                item.qualified = item.qualified && gate.reached(item.threeBV, item.dom);
        }
        return true;
    });
    workspace.clear();
    if (check.cancelled()) return Status::Cancelled;
    return ok ? Status::Ok : Status::MemoryLimit;
}

} // 命名空间 mss::zini
