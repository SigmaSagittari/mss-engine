#include "algo/thrp_engine/dom/dom.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <type_traits>
#include <utility>

#include "algo/thrp_engine/base/click_plans.h"
#include "core/assert.h"
#include "core/compiler.h"
#include "core/datastructure/bit_mask.h"

namespace mss::thrp {

struct Dom::Workspace {
    enum class Kind { None, Number, Zero, Flag, Anchor };

    struct Item {
        Kind kind;
        int first, last, slot;
        int count, left, weight;
        mss::size_t offset;
        Item() : kind(Kind::None), first(-1), last(-1), slot(-1), count(0), left(0), weight(0), offset(0) {}
    };

    // 计费项来自中心及其八邻格。已揭中心以一个免费起点替代自身的单开。
    struct Chord {
        // 危险：按格批量预留；build 只填候选中心的有效项和邻边，容量与余量分别在下界及排序前写入。
        int items[9], size;
        int edges[8], degree; // 能直接互开的候选中心。归约后去掉已由零区或起点连接的边。
        int capacity, left;
        bool queued;
        unsigned long long bases, flags, seeds;
    };

    struct Component {
        int first, count, singles, lower;
        long long weight;
    };

    struct Choice {
        int center;
        mss::size_t previous;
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

    struct Masks {
        unsigned long long active, fresh, numbers, flags, close, center, seeds, newSeeds, neighbors;
    };

    struct Step {
        vector<Masks> masks;
        vector<unsigned long long> merged;
        vector<int> buckets;
    };

    struct Graph {
        Topology topology;
        ClickPlans::Frontier frontier;
        DynamicBitset mines, zeros, candidates, chosen;
        vector<int> parent, order, rank;
        vector<Chord> chords;
        vector<Item> items;
        vector<Component> parts;
        vector<int> best, delta, members;
        int cells;
    } graph;
    DynamicBitset flags;
    vector<int> queue, zeroId;
    struct Search {
        vector<int> available, score;
        vector<Choice> history;
        Layer layers[2];
        Step step;
    } search;
};

MSS_NOINLINE Dom::Workspace &Dom::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

template <class Graph>
void Dom::build(Graph &graph, const Grid<char> *layout, const Position::State *position, const DynamicBitset *island,
                const DynamicBitset *knownMines) {
    Topology &topology = graph.topology;
    ClickPlans::Frontier &frontier = graph.frontier;
    DynamicBitset &mines = graph.mines;
    DynamicBitset &zeros = graph.zeros;
    DynamicBitset &candidates = graph.candidates;
    vector<int> &queue = getWorkspace().queue;
    vector<int> &zeroId = getWorkspace().zeroId;
    vector<Workspace::Chord> &chords = graph.chords;
    vector<Workspace::Item> &items = graph.items;
    int &cells = graph.cells;
    const probability::ObservedBoard::Result *board = position ? &position->board : nullptr;
    topology.reset(layout ? layout->rows() : board->cells.rows(), layout ? layout->cols() : board->cells.cols());
    cells = topology.cellCount();
    if (board) {
        assert_(board->cells.rows() == topology.rows() && board->cells.cols() == topology.cols(), "雷图与观测尺寸不同");
        ClickPlans().build(topology, *board, frontier);
    } else {
        frontier.hidden.resize(cells);
        frontier.hidden.setAll();
        frontier.centers.resize(cells);
        frontier.centers.clear();
    }
    if (island) {
        assert_(island->size() == cells && knownMines->size() == cells, "孤岛位集与盘面尺寸不同");
        island->forEachSetBit([&](int cell) {
            assert_(frontier.hidden.test(cell), "孤岛只能包含未揭格");
            if (knownMines->test(cell)) return;
            for (int n : topology.adjacent(cell))
                assert_(!frontier.hidden.test(n) || island->test(n), "孤岛与岛外未揭格相邻");
        });
        for (int i = 0; i < cells; ++i) {
            if (!frontier.centers.test(i)) continue;
            for (int n : topology.adjacent(i))
                if (frontier.hidden.test(n) && !island->test(n)) {
                    frontier.centers.reset(i);
                    break;
                }
        }
        frontier.hidden &= *island;
        mines = *knownMines;
    } else if (knownMines) {
        mines = *knownMines;
    } else {
        mines.resize(cells);
        mines.clear();
        if (board) {
            frontier.hidden.forEachSetBit([&](int i) {
                if ((*layout)[0][i]) mines.set(i);
            });
        } else {
            for (int i = 0; i < cells; ++i)
                if ((*layout)[0][i]) mines.set(i);
        }
    }

    zeros = frontier.hidden;
    zeros.andNot(mines);
    mines.forEachSetBit([&](int i) {
        for (int n : topology.adjacent(i))
            zeros.reset(n);
    });
    zeroId.resize(cells);
    std::fill_n(zeroId.data, cells, -1);
    items.resize((mss::size_t)cells + 1);
    std::fill_n(items.data, items.size, Workspace::Item{});
    zeros.forEachSetBit([&](int start) {
        if (zeroId[start] >= 0) return;
        items[start].kind = Workspace::Kind::Zero;
        queue.clear();
        queue.push_back(start);
        zeroId[start] = start;
        for (int j = 0; j < queue.size; ++j)
            for (int n : topology.adjacent(queue[j]))
                if (zeros.test(n) && zeroId[n] < 0) {
                    zeroId[n] = start;
                    queue.push_back(n);
                }
    });

    candidates = frontier.hidden;
    candidates.andNot(mines);
    candidates.andNot(zeros);
    candidates.forEachSetBit([&](int c) {
        for (int n : topology.adjacent(c))
            if (zeros.test(n)) return;
        items[c].kind = Workspace::Kind::Number;
    });
    mines.forEachSetBit([&](int m) {
        if (!position || !position->usedFlags.test(m)) items[m].kind = Workspace::Kind::Flag;
    });
    items[cells].kind = Workspace::Kind::Anchor;
    candidates |= frontier.centers;
    chords.resize(cells);
    candidates.forEachSetBit([&](int c) {
        Workspace::Chord &chord = chords[c];
        chord.size = chord.degree = 0;
        chord.bases = chord.flags = chord.seeds = 0;
        chord.queued = false;
        if (items[c].kind == Workspace::Kind::Number) chord.items[chord.size++] = c;
        if (frontier.centers.test(c)) chord.items[chord.size++] = cells;
        for (int n : topology.adjacent(c)) {
            if (candidates.test(n)) chord.edges[chord.degree++] = n;
            const int id = zeroId[n] < 0 ? n : zeroId[n];
            if (items[id].kind == Workspace::Kind::None ||
                (zeroId[n] >= 0 && (std::find(chord.items, chord.items + chord.size, id) != chord.items + chord.size)))
                continue;
            chord.items[chord.size++] = id;
        }
        // 折叠格号只用于快速排除，发生碰撞时仍按原格号核对。
        for (int i = 0; i < chord.size; ++i) {
            const int id = chord.items[i];
            Workspace::Item &item = items[id];
            ++item.count;
            const unsigned long long bit = 1ULL << (id % 64);
            if (item.kind == Workspace::Kind::Flag)
                chord.flags |= bit;
            else {
                chord.bases |= bit;
                if (item.kind != Workspace::Kind::Number) chord.seeds |= bit;
            }
        }
    });
}

// 共用零区的中心在该零区展开后可互达，已揭中心都有免费起点。
template <class Graph>
bool Dom::linked(Graph &graph, int a, int b) {
    vector<Workspace::Chord> &chords = graph.chords;
    vector<Workspace::Item> &items = graph.items;
    int &cells = graph.cells;
    const Workspace::Chord &from = chords[a];
    if (!(from.seeds & chords[b].seeds)) return false;
    for (int i = 0; i < from.size; ++i) {
        const int id = from.items[i];
        if ((items[id].kind == Workspace::Kind::Zero || id == cells) &&
            (std::find(chords[b].items, chords[b].items + chords[b].size, id) != chords[b].items + chords[b].size))
            return true;
    }
    return false;
}

template <class Graph>
bool Dom::redundant(Graph &graph, int c) {
    DynamicBitset &candidates = graph.candidates;
    vector<Workspace::Chord> &chords = graph.chords;
    vector<Workspace::Item> &items = graph.items;
    const Workspace::Chord &from = chords[c];
    int gain = -2;
    for (int i = 0; i < from.size; ++i) {
        const Workspace::Item &item = items[from.items[i]];
        if (item.kind == Workspace::Kind::Flag)
            gain -= item.count == 1;
        else
            ++gain;
    }
    // 删除 c 后，每个断开的邻组至多补一次单开。已计入的零区、起点及
    // 独立数字中心各自能抵消一次。其余邻组的代表必须两两不相连。
    if (gain <= 0) {
        int other[8], count = 0;
        for (int i = 0; i < from.degree; ++i) {
            const int d = from.edges[i];
            if (candidates.test(d) && items[d].kind != Workspace::Kind::Number && !linked(graph, c, d)) other[count++] = d;
        }
        if (gain + count <= 0) return true;
        int conflicts[8]{}, covered[8]{};
        for (int i = 0; i < count; ++i) {
            const Workspace::Chord &d = chords[other[i]];
            for (int j = 0; j < from.size; ++j) {
                const int id = from.items[j];
                if (items[id].kind == Workspace::Kind::Number && (std::find(d.items, d.items + d.size, id) != d.items + d.size))
                    covered[i] |= 1 << j;
            }
            for (int j = i + 1; j < count; ++j)
                if (std::find(d.edges, d.edges + d.degree, other[j]) != d.edges + d.degree || linked(graph, other[i], other[j]))
                    conflicts[i] |= 1 << j;
        }
        auto improves = [&]<class Self>(Self &self, unsigned left, int extra, int hits) -> bool {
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
    for (int i = 0; i < from.degree; ++i) {
        const int d = from.edges[i];
        if (!candidates.test(d)) continue;
        const Workspace::Chord &to = chords[d];
        if ((from.bases & ~to.bases) || (to.flags & ~from.flags)) continue;
        bool covers = true;
        for (int j = 0; j < from.size && covers; ++j) {
            const int id = from.items[j];
            if (items[id].kind != Workspace::Kind::Flag && !(std::find(to.items, to.items + to.size, id) != to.items + to.size))
                covers = false;
        }
        for (int j = 0; j < to.size && covers; ++j) {
            const int id = to.items[j];
            if (items[id].kind == Workspace::Kind::Flag &&
                !(std::find(from.items, from.items + from.size, id) != from.items + from.size))
                covers = false;
        }
        for (int j = 0; j < from.degree && covers; ++j) {
            const int n = from.edges[j];
            if (n == d || !candidates.test(n)) continue;
            if (std::find(to.edges, to.edges + to.degree, n) == to.edges + to.degree && !linked(graph, d, n)) covers = false;
        }
        if (covers) return true;
    }
    return false;
}

template <class Graph>
void Dom::prune(Graph &graph) {
    Topology &topology = graph.topology;
    DynamicBitset &candidates = graph.candidates;
    vector<int> &queue = getWorkspace().queue;
    vector<Workspace::Chord> &chords = graph.chords;
    vector<Workspace::Item> &items = graph.items;
    queue.clear();
    auto enqueue = [&](int c) {
        if (!candidates.test(c) || chords[c].queued) return;
        chords[c].queued = true;
        queue.push_back(c);
    };
    candidates.forEachSetBit(enqueue);
    while (queue.size) {
        const int c = queue[--queue.size];
        chords[c].queued = false;
        if (!redundant(graph, c)) continue;
        candidates.reset(c);
        const Workspace::Chord &from = chords[c];
        for (int i = 0; i < from.degree; ++i)
            enqueue(from.edges[i]);
        for (int i = 0; i < from.size; ++i) {
            const int id = from.items[i];
            if (--items[id].count == 1 && items[id].kind == Workspace::Kind::Flag)
                for (int n : topology.adjacent(id))
                    enqueue(n);
        }
    }
}

template <class Graph>
int Dom::find(Graph &graph, int cell) {
    vector<int> &parent = graph.parent;
    while (parent[cell] != cell) {
        parent[cell] = parent[parent[cell]];
        cell = parent[cell];
    }
    return cell;
}

template <class Graph>
void Dom::join(Graph &graph, int a, int b) {
    vector<int> &parent = graph.parent;
    a = find(graph, a);
    b = find(graph, b);
    if (a != b) parent[b] = a;
}

// 共享数字、旗或零区，以及可以直接互开的中心必须一起求。已揭中心
// 之间的免费起点不会耦合两个分量，所以分量内才引入 Anchor。
template <class Graph>
int Dom::partition(Graph &graph) {
    DynamicBitset &candidates = graph.candidates;
    vector<int> &parent = graph.parent;
    vector<int> &order = graph.order;
    vector<int> &rank = graph.rank;
    vector<Workspace::Chord> &chords = graph.chords;
    vector<Workspace::Item> &items = graph.items;
    vector<Workspace::Component> &parts = graph.parts;
    vector<int> &members = graph.members;
    int &cells = graph.cells;
    parent.resize(cells);
    rank.resize(cells);
    candidates.forEachSetBit([&](int c) { parent[c] = c; });
    candidates.forEachSetBit([&](int c) {
        Workspace::Chord &chord = chords[c];
        for (int i = 0; i < chord.size; ++i) {
            const int id = chord.items[i];
            if (id == cells) continue;
            int &first = items[id].first;
            if (first < 0)
                first = c;
            else
                join(graph, first, c);
        }
        int k = 0;
        for (int i = 0; i < chord.degree; ++i) {
            const int d = chord.edges[i];
            if (!candidates.test(d) || linked(graph, c, d)) continue;
            if (c < d) join(graph, c, d);
            chord.edges[k++] = d;
        }
        chord.degree = k;
    });
    parts.clear();
    std::fill_n(rank.data, cells, -1);
    candidates.forEachSetBit([&](int c) {
        const int root = find(graph, c);
        parent[c] = root;
        if (rank[root] < 0) {
            rank[root] = (int)parts.size;
            parts.push_back({});
        }
        ++parts[rank[root]].count;
    });
    int count = 0;
    for (int i = 0; i < parts.size; ++i) {
        count += parts[i].count;
        parts[i].first = count;
    }
    order.resize(count);
    candidates.forEachSetBit([&](int c) { order[--parts[rank[parent[c]]].first] = c; });
    int fixed = 0;
    members.clear();
    for (int id = 0; id < cells; ++id) {
        Workspace::Item &item = items[id];
        if (item.kind == Workspace::Kind::Number || item.kind == Workspace::Kind::Zero) {
            if (item.first < 0)
                ++fixed;
            else
                ++parts[rank[parent[item.first]]].singles;
        }
        item.first = -1;
        item.offset = members.size;
        members.resize(members.size + item.count);
    }
    for (int i = 0; i < count; ++i) {
        const int c = order[i];
        const Workspace::Chord &chord = chords[c];
        for (int j = 0; j < chord.size; ++j) {
            Workspace::Item &item = items[chord.items[j]];
            if (item.kind != Workspace::Kind::Anchor) members[item.offset + item.left++] = c;
        }
    }
    if (parts.size > 1)
        std::sort(parts.data, parts.data + parts.size,
                  [](const Workspace::Component &a, const Workspace::Component &b) { return a.count < b.count; });
    return fixed;
}

// 把每面旗的一击平分给能用它的中心。对每个独立数字分配权重，
// 保证单开最多分一击，每个中心覆盖的权重不超过双击和分摊的旗费。
// 840 可被 1 到 8 整除。无免费起点的分量至少还有一次启动单开。

template <class Graph, class Component>
void Dom::lowerBound(Graph &graph, Component &part) {
    vector<int> &order = graph.order;
    vector<Workspace::Chord> &chords = graph.chords;
    vector<Workspace::Item> &items = graph.items;
    vector<int> &members = graph.members;
    int &cells = graph.cells;
    constexpr int scale = 840;
    bool anchored = false;
    const int end = part.first + part.count;
    for (int i = part.first; i < end; ++i) {
        Workspace::Chord &chord = chords[order[i]];
        chord.capacity = scale;
        for (int j = 0; j < chord.size; ++j) {
            const int id = chord.items[j];
            if (items[id].kind == Workspace::Kind::Flag) chord.capacity += scale / items[id].count;
            if (id == cells) anchored = true;
        }
    }
    long long sum = 0;
    for (int i = part.first; i < end; ++i) {
        const Workspace::Chord &chord = chords[order[i]];
        for (int j = 0; j < chord.size; ++j) {
            const int id = chord.items[j];
            Workspace::Item &unit = items[id];
            if (unit.kind != Workspace::Kind::Number || unit.first >= 0) continue;
            unit.first = i;
            int weight = scale;
            const int *list = members.data + unit.offset;
            for (int k = 0; k < unit.count; ++k)
                weight = std::min(weight, chords[list[k]].capacity);
            for (int k = 0; k < unit.count; ++k)
                chords[list[k]].capacity -= weight;
            unit.weight = weight;
            sum += weight;
        }
    }
    part.weight = sum;
    part.lower = std::min(part.singles, (int)((sum + scale - 1) / scale) + !anchored);
}

// 中心的格号兼作它的接触位和独立数字位。零区只占一个接触位，
// 无论其边界有多长。最后一次使用后即可回收。
template <class Graph>
void Dom::intervals(Graph &graph, const int *start, int count) {
    vector<int> &rank = graph.rank;
    vector<Workspace::Chord> &chords = graph.chords;
    vector<Workspace::Item> &items = graph.items;
    vector<int> &delta = graph.delta;
    for (int i = 0; i < count; ++i) {
        const int c = start[i];
        rank[c] = i;
        items[c].first = -1;
        const Workspace::Chord &chord = chords[c];
        for (int j = 0; j < chord.size; ++j)
            items[chord.items[j]].first = -1;
    }
    std::fill_n(delta.data, count, 0);
    auto visit = [&](int id, int i) {
        Workspace::Item &item = items[id];
        if (item.first < 0) {
            item.first = item.last = i;
            ++delta[i];
        } else
            ++delta[item.last];
        item.last = i;
        --delta[i];
    };
    for (int i = 0; i < count; ++i) {
        const int c = start[i];
        const Workspace::Chord &chord = chords[c];
        int last = i;
        for (int j = 0; j < chord.size; ++j)
            visit(chord.items[j], i);
        for (int j = 0; j < chord.degree; ++j) {
            const int d = chord.edges[j];
            last = std::max(last, rank[d]);
        }
        delta[i] += 2;
        delta[last] -= 2;
    }
}

// 在当前顺序的一段窗口内，优先处理能关闭最多作用域的中心。
template <class Graph>
void Dom::greedy(Graph &graph, int *start, int count, int window, bool reverse, vector<int> &score) {
    vector<Workspace::Chord> &chords = graph.chords;
    vector<Workspace::Item> &items = graph.items;
    vector<int> &best = graph.best;
    vector<int> &members = graph.members;
    int &cells = graph.cells;
    score.resize(cells);
    for (int i = 0; i < count; ++i) {
        const int c = start[i] = best[reverse ? count - i - 1 : i];
        Workspace::Chord &chord = chords[c];
        int value = chord.degree != 0;
        for (int j = 0; j < chord.size; ++j) {
            Workspace::Item &item = items[chord.items[j]];
            item.left = item.count;
            value += item.count > 1;
        }
        chord.left = chord.degree + 1;
        score[c] = value + chord.degree;
    }
    auto update = [&](int &left, int size, const int *list, int owner) {
        const int drop = (left == size) + (left == 2);
        if (--left && drop) {
            if (owner >= 0) score[owner] -= drop;
            for (int j = 0; j < size - (owner >= 0); ++j)
                score[list[j]] -= drop;
        }
    };
    for (int i = 0; i < count; ++i) {
        int pick = i;
        for (int j = i + 1; j < std::min(i + window, count); ++j)
            if (score[start[j]] < score[start[pick]]) pick = j;
        const int c = start[pick];
        std::copy_backward(start + i, start + pick, start + pick + 1);
        start[i] = c;
        Workspace::Chord &chord = chords[c];
        for (int j = 0; j < chord.size; ++j) {
            Workspace::Item &item = items[chord.items[j]];
            if (item.kind != Workspace::Kind::Anchor) update(item.left, item.count, members.data + item.offset, -1);
        }
        // 已处理的中心不再计入相邻候选的剩余度数。
        update(chord.left, chord.degree + 1, chord.edges, c);
        for (int j = 0; j < chord.degree; ++j) {
            const int d = chord.edges[j];
            --score[d];
            Workspace::Chord &near = chords[d];
            update(near.left, near.degree + 1, near.edges, d);
        }
    }
}

template <class Graph, class Component, class Search>
int Dom::schedule(Graph &graph, Search &search, const Component &part) {
    vector<int> &score = search.score;
    Topology &topology = graph.topology;
    vector<int> &order = graph.order;
    vector<int> &rank = graph.rank;
    vector<Workspace::Chord> &chords = graph.chords;
    vector<Workspace::Item> &items = graph.items;
    vector<int> &best = graph.best;
    vector<int> &delta = graph.delta;
    vector<int> &available = search.available;
    int &cells = graph.cells;
    const int count = part.count, cols = topology.cols();
    int *start = order.data + part.first;
    items[cells].slot = -1;
    best.resize(count);
    delta.resize(count);
    // 先比较行列扫描，再按窗口重排。优先压低峰值，同时避免长时间维持宽前沿。
    double minimum = 0;
    for (int direction = 0; direction < 8; ++direction) {
        if (direction == 1) std::reverse(start, start + count);
        if (direction >= 4)
            greedy(graph, start, count, direction < 6 ? 12 : 24, direction % 2, score);
        else if (direction >= 2) {
            for (int i = 0; i < count; ++i) {
                const int c = start[i];
                rank[c] = (direction == 2 ? c % cols : cols - 1 - c % cols) * topology.rows() + c / cols;
            }
            std::sort(start, start + count, [&](int a, int b) { return rank[a] < rank[b]; });
        }
        intervals(graph, start, count);
        int width = 0, peak = 0;
        double work = 0;
        for (int i = 0; i < count; ++i) {
            width += delta[i];
            peak = std::max(peak, width);
            work += (double)width * width * width;
        }
        work += (double)peak * peak * peak * count / 3.0;
        if (!direction || work < minimum) {
            minimum = work;
            std::copy_n(start, count, best.data);
        }
        if (peak <= 16) break; // 前沿已窄时，继续试序的代价通常高于节省的转移。
    }
    std::copy_n(best.data, count, start);
    intervals(graph, start, count);
    available.clear();
    int slots = 0;
    auto assign = [&](int id) {
        Workspace::Item &item = items[id];
        if (item.slot < 0) item.slot = available.size ? available[--available.size] : slots++;
    };
    for (int i = 0; i < count; ++i) {
        const int c = start[i];
        const Workspace::Chord &chord = chords[c];
        for (int j = 0; j < chord.size; ++j)
            assign(chord.items[j]);
        for (int j = 0; j < chord.degree; ++j) {
            const int d = chord.edges[j];
            if (rank[d] > i) assign(d);
        }
        for (int j = 0; j < chord.size; ++j) {
            const Workspace::Item &item = items[chord.items[j]];
            if (item.last == i) available.push_back(item.slot);
        }
        if (items[c].kind == Workspace::Kind::None && items[c].slot >= 0) available.push_back(items[c].slot);
    }
    return (slots + 63) / 64;
}

template <bool Cancellable, class Stop, class Graph, class Component, class Search>
int Dom::component(Stop *task, Graph &graph, Search &search, const Component &part, int limit, Trace trace) {
    DynamicBitset &chosen = graph.chosen;
    vector<int> &order = graph.order;
    vector<int> &rank = graph.rank;
    vector<Workspace::Chord> &chords = graph.chords;
    vector<Workspace::Item> &items = graph.items;
    vector<Workspace::Choice> &history = search.history;
    Workspace::Layer(&layers)[2] = search.layers;
    Workspace::Step &step = search.step;
    int &cells = graph.cells;
    constexpr int scale = 840;
    const int width = schedule(graph, search, part);
    vector<Workspace::Masks> &masks = step.masks;
    vector<unsigned long long> &merged = step.merged;
    vector<int> &buckets = step.buckets;
    // 可达集合相同时，右侧每组至少与左侧一组相交，合并损失至少为右侧多出的组数。
    // 调用前已扣除掩码差额并检查组数差。
    auto dominates = []<class Width>(const unsigned long long *x, const unsigned long long *y,
                                      int groupsA, int groupsB, int gap, Width width) {
        if (groupsA <= 1 || groupsB <= 1) return true;
        const unsigned long long *left = x + 2 * width, *right = y + 2 * width;
        if (groupsA == groupsB && !std::memcmp(left, right, groupsA * width * sizeof(unsigned long long))) return true;
        // 拆分 b 的组不会减少以后能获得的合并次数。反过来，a 的一个组
        // 同时承接 b 的 k 个组时，最多损失 k-1 次合并。
        for (int i = 0; i < groupsA; ++i) {
            int contacts = 0;
            for (int j = 0; j < groupsB; ++j) {
                unsigned long long overlap = 0;
                for (int w = 0; w < width; ++w)
                    overlap |= left[i * width + w] & right[j * width + w];
                contacts += overlap != 0;
            }
            gap -= std::max(0, contacts - 1);
            if (gap < 0) return false;
        }
        return true;
    };

    auto insert = [&]<class Width>(Workspace::Layer &layer, Workspace::Entry entry, Width width) {
        unsigned long long *data = layer.data.data + entry.offset;
        unsigned long long key = 0;
        for (int w = 0; w < width; ++w)
            key ^= std::rotl(data[width + w], (w * 13) % 64);
        key ^= key >> 32;
        int &head = buckets[(key * UINT64_C(11400714819323198485) >> 32) & (buckets.size - 1)];
        int *link = &head;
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
                forward -= CountBits()(data[w] & ~old[w]);
                reverse -= CountBits()(old[w] & ~data[w]);
            }
            const int extra = entry.groups - other.groups;
            if (forward >= std::max(0, extra) && dominates(old, data, other.groups, entry.groups, forward, width)) return;
            if (reverse >= std::max(0, -extra) && dominates(data, old, entry.groups, other.groups, reverse, width)) {
                other.cost = -1;
                *link = other.next;
            } else
                link = &other.next;
        }
        entry.next = head;
        head = (int)layer.entries.size;
        layer.entries.push_back(entry);
        layer.data.size = entry.offset + (entry.groups + 2) * width;
    };

    auto advance = [&]<class Width>(const Workspace::Layer &from, Workspace::Layer &to, Width width, int limit, int future) {
        to.clear();
        buckets.resize(std::bit_ceil((unsigned long long)from.entries.size * 2));
        std::fill_n(buckets.data, buckets.size, -1);
        // 先扣除全部数字，再逐状态加回没有收益的数字。旗和数字占不同位。
        int initialCost = 2, initialGroups = 0;
        for (int w = 0; w < width; ++w) {
            const Workspace::Masks &m = masks[w];
            initialCost -= CountBits()(m.newSeeds) + CountBits()(m.numbers);
            initialGroups += CountBits()(m.newSeeds & ~m.close);
        }
        for (int i = 0; i < from.entries.size; ++i) {
            if constexpr (Cancellable) {
                if (i && !(i & 1023) && !task->running()) {
                    to.clear();
                    return;
                }
            }
            const Workspace::Entry &entry = from.entries[i];
            if (entry.cost < 0) continue;
            const unsigned long long *old = from.data.data + entry.offset;
            // 选中先记一次双击和一次启动。每接入一个已存在的组就抵消一次启动，
            // 再按首次使用的旗和新覆盖的独立数字结算差额。
            int change = initialCost, shared = 0, overlap = 0, remaining = initialGroups;
            bool centerGain = false;
            for (int w = 0; w < width; ++w) {
                const Workspace::Masks &m = masks[w];
                const unsigned long long paid = m.flags & ~old[w], gain = m.numbers & (old[w] | m.fresh);
                change += CountBits()(paid | (m.numbers & ~gain));
                shared += CountBits()(paid & ~m.close);
                overlap += CountBits()(gain & ~m.close);
                centerGain |= (gain & m.center & ~m.close) != 0;
                merged[w] = m.newSeeds & ~m.close;
            }
            const unsigned long long *groups = old + 2 * width;
            for (int j = 0; j < entry.groups; ++j) {
                const unsigned long long *group = groups + j * width;
                unsigned long long touches = 0, live = 0;
                for (int w = 0; w < width; ++w) {
                    const Workspace::Masks &m = masks[w];
                    touches |= group[w] & (m.center | m.seeds);
                    live |= group[w] & ~(m.center | m.close);
                }
                if (!touches) continue;
                --change;
                remaining += live != 0;
                for (int w = 0; w < width; ++w)
                    merged[w] |= group[w] & ~(masks[w].center | masks[w].close);
            }
            int contacts = 0;
            for (int w = 0; w < width; ++w) {
                const Workspace::Masks &m = masks[w];
                contacts += CountBits()(m.neighbors & ~merged[w] & ~(m.numbers & (old[w] | m.fresh)));
                merged[w] |= m.neighbors;
            }
            // 后续双击若接入当前尚未覆盖的数字中心，也必然重复覆盖它，抵消一次接入收益。
            const bool take = change < shared + std::max(0, contacts - centerGain);
            // 反过来，若没有可延续的旧组，重复覆盖中心也必然省下一次启动。
            const bool skip = !take || -change < overlap + std::max(-centerGain, remaining - 1);
            for (int select = !skip; select <= (int)take; ++select) {
                const int cost = entry.cost + (select ? change : 0);
                const mss::size_t start = to.data.size;
                // 跳过时最多新增中心和八邻格中的九个起点。通过支配检查后才提交行数。
                to.data.resize(start + (entry.groups + 2 + 9) * (mss::size_t)width);
                to.data.size = start;
                unsigned long long *out = to.data.data + start;
                int refund = future;
                for (int w = 0; w < width; ++w) {
                    const Workspace::Masks &m = masks[w];
                    unsigned long long good = old[w] | m.fresh;
                    if (select) good = (good | m.flags) & ~m.numbers;
                    out[w] = good & ~m.close;
                    // 合并不改变组的并集，只需移除过期接触并加入本步的新接触。
                    const unsigned long long added = select ? merged[w] : (m.newSeeds & ~m.close);
                    out[width + w] = (old[width + w] & ~(m.center | m.close)) | added;
                    refund += CountBits()(out[w] & m.active);
                }
                int count = 0;
                unsigned long long *rows = out + 2 * width;
                for (int j = 0; j < entry.groups; ++j) {
                    const unsigned long long *group = groups + j * width;
                    unsigned long long live = 0, touches = 0;
                    for (int w = 0; w < width; ++w) {
                        const Workspace::Masks &m = masks[w];
                        touches |= group[w] & (m.center | m.seeds);
                        live |= rows[count * width + w] = group[w] & ~(m.center | m.close);
                    }
                    count += (live != 0) & (!select | (touches == 0));
                }
                if (select) {
                    unsigned long long live = 0;
                    for (int w = 0; w < width; ++w)
                        live |= rows[count * width + w] = merged[w];
                    if (live) ++count;
                } else {
                    for (int w = 0; w < width; ++w)
                        for (unsigned long long bits = masks[w].newSeeds & ~masks[w].close; bits; bits &= bits - 1) {
                            std::fill_n(rows + count * width, width, 0);
                            rows[count++ * width + w] = bits & -bits;
                        }
                }
                if (cost - count - refund <= limit) insert(to, {start, entry.previous, cost, count, -1, (bool)select}, width);
            }
        }
    };
    step.masks.resize(width);
    step.merged.resize(width);
    std::fill_n(step.masks.data, width, Workspace::Masks{});
    history.clear();
    Workspace::Layer *from = layers, *to = layers + 1;
    from->clear();
    from->data.resize(2 * width);
    std::fill_n(from->data.data, 2 * width, 0);
    from->entries.push_back({0, 0, part.singles, 0, -1, false});
    int future = part.singles, sharedFlags = 0;
    long long weight = part.weight;
    for (int i = 0; i < part.count; ++i) {
        const int c = order[part.first + i];
        const Workspace::Chord &chord = chords[c];
        for (int w = 0; w < width; ++w) {
            Workspace::Masks &m = step.masks[w];
            const unsigned long long active = m.active & ~m.close;
            m = {};
            m.active = active;
        }
        auto set = [&](int id, unsigned long long Workspace::Masks::*field) {
            const int slot = items[id].slot;
            step.masks[slot / 64].*field |= 1ULL << (slot % 64);
        };
        if (items[c].slot >= 0) set(c, &Workspace::Masks::center);
        for (int j = 0; j < chord.degree; ++j) {
            const int d = chord.edges[j];
            if (rank[d] > i) set(d, &Workspace::Masks::neighbors);
        }
        for (int j = 0; j < chord.size; ++j) {
            const int id = chord.items[j];
            const Workspace::Item &item = items[id];
            if (item.last == i) set(id, &Workspace::Masks::close);
            if (item.kind == Workspace::Kind::Flag) {
                set(id, &Workspace::Masks::flags);
                sharedFlags += (item.first == i) - (item.last == i);
            } else if (item.kind == Workspace::Kind::Number) {
                set(id, &Workspace::Masks::numbers);
                if (item.first == i) {
                    set(id, &Workspace::Masks::active);
                    set(id, &Workspace::Masks::fresh);
                    weight -= item.weight;
                    --future;
                }
            } else {
                set(id, &Workspace::Masks::seeds);
                if (item.first == i) {
                    set(id, &Workspace::Masks::newSeeds);
                    if (id != cells) --future;
                }
            }
        }
        // 尚未触及的数字只能由后续操作解决。跨过当前分界的旗可能已经付过，
        // 每面至多从剩余权重中扣一击。其余单开才允许作为可节省的击数。
        const int refund = future - std::max(0, (int)((weight + scale - 1) / scale) - sharedFlags);
        if (width == 1)
            advance(*from, *to, std::integral_constant<int, 1>{}, limit, refund);
        else
            advance(*from, *to, width, limit, refund);
        if (!to->entries.size) return -1;
        if (trace != Trace::None)
            for (int j = 0; j < to->entries.size; ++j) {
                Workspace::Entry &entry = to->entries[j];
                if (entry.cost < 0 || !entry.selected) continue;
                if (trace == Trace::First) {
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
        std::swap(from, to);
    }
    const Workspace::Entry &bestEntry = from->entries[from->entries.size - 1];
    if (trace == Trace::First) {
        if (bestEntry.previous) chosen.set(bestEntry.previous - 1);
    } else if (trace != Trace::None)
        for (mss::size_t id = bestEntry.previous; id; id = history[id - 1].previous)
            chosen.set(history[id - 1].center);
    return bestEntry.cost;
}

template <class Graph>
int Dom::solve(Graph &graph, int budget, Trace trace) {
    DynamicBitset &chosen = graph.chosen;
    vector<Workspace::Component> &parts = graph.parts;
    int &cells = graph.cells;
    if (trace != Trace::None) {
        chosen.resize(cells);
        chosen.clear();
    }
    prune(graph);
    int total = partition(graph);
    if (budget < 0) budget = cells;
    if (total > budget) return -1;
    Workspace::Search &search = getWorkspace().search;
    int pending = 0;
    for (int i = 0; i < parts.size; ++i) {
        Workspace::Component &part = parts[i];
        lowerBound(graph, part);
        pending += part.lower;
        if (total + pending > budget) return -1;
    }
    return Cancellation::Check().dispatch([&]<bool Cancellable>(Cancellation *task) {
        for (int i = 0; i < parts.size; ++i) {
            const Workspace::Component &part = parts[i];
            pending -= part.lower;
            const int cost = component<Cancellable>(task, graph, search, part, std::min(part.singles, budget - total - pending), trace);
            if (cost < 0) return -1;
            total += cost;
        }
        return total;
    });
}

template <class Graph>
void Dom::replay(Graph &graph, DynamicBitset &flags, vector<Move> &moves) {
    Topology &topology = graph.topology;
    ClickPlans::Frontier &frontier = graph.frontier;
    DynamicBitset &mines = graph.mines;
    DynamicBitset &zeros = graph.zeros;
    DynamicBitset &chosen = graph.chosen;
    vector<int> &queue = getWorkspace().queue;
    vector<int> &order = graph.order;
    int &cells = graph.cells;
    ClickPlans plans;
    DynamicBitset &hidden = frontier.hidden;
    order.clear();
    auto enqueue = [&](int c) {
        if (chosen.test(c)) order.push_back(c);
    };
    chosen.forEachSetBit([&](int c) {
        if (!hidden.test(c)) enqueue(c);
    });
    auto reveal = [&](int cell) {
        if (!hidden.test(cell) || mines.test(cell)) return;
        hidden.reset(cell);
        flags.reset(cell);
        enqueue(cell);
        if (zeros.test(cell)) queue.push_back(cell);
    };
    auto expand = [&]() {
        for (int i = 0; i < queue.size; ++i)
            for (int n : topology.adjacent(queue[i]))
                reveal(n);
        queue.clear();
    };
    auto open = [&](int cell) {
        moves.push_back(plans.open(cell).move);
        reveal(cell);
        expand();
    };
    queue.clear();
    int first = 0;
    for (;;) {
        if (!order.size) {
            // 优先执行已揭中心。没有可执行的中心时才启动下一组。
            while (first < cells && !chosen.test(first))
                ++first;
            if (first == cells) break;
            int seed = first;
            for (int n : topology.adjacent(first))
                if (zeros.test(n) && hidden.test(n)) {
                    seed = n;
                    break;
                }
            open(seed);
        }
        const int c = order[--order.size];
        chosen.reset(c);
        int target = 0;
        bool opens = false;
        const span<const int> near = topology.adjacent(c);
        for (int i = 0; i < near.size; ++i) {
            if (mines.test(near[i]))
                target |= 1 << i;
            else if (hidden.test(near[i]))
                opens = true;
        }
        if (!opens) continue;
        frontier.centers.set(c);
        const ClickPlans::Plan plan = plans.chord(topology, frontier, flags, c, (std::uint8_t)target);
        moves.push_back(plan.move);
        for (int i = 0; i < near.size; ++i) {
            if (plan.move.addFlags & (1 << i)) flags.set(near[i]);
            if (plan.opened & (1 << i)) reveal(near[i]);
        }
        expand();
    }
    zeros.forEachSetBit([&](int cell) {
        if (hidden.test(cell)) open(cell);
    });
    for (int cell = 0; cell < cells; ++cell)
        if (hidden.test(cell) && !mines.test(cell)) open(cell);
}

int Dom::minimum(const Grid<char> &mines) { return minimum(mines, -1); }

int Dom::minimum(const Grid<char> &mines, const Position::State &position) { return minimum(mines, position, -1); }

int Dom::minimum(const Grid<char> &mines, int budget) {
    Workspace::Graph &graph = getWorkspace().graph;
    build(graph, &mines, nullptr, nullptr, nullptr);
    return solve(graph, budget, Trace::None);
}

int Dom::minimum(const Grid<char> &mines, const Position::State &position, int budget) {
    const int paid = position.clicks();
    if (budget >= 0 && paid > budget) return -1;
    Workspace::Graph &graph = getWorkspace().graph;
    build(graph, &mines, &position, nullptr, nullptr);
    const int cost = solve(graph, budget < 0 ? -1 : budget - paid, Trace::None);
    return cost < 0 ? -1 : paid + cost;
}

int Dom::plan(const Grid<char> &mines, vector<Move> &moves) { return plan(mines, -1, moves); }

int Dom::plan(const Grid<char> &mines, int budget, vector<Move> &moves) {
    moves.clear();
    Workspace::Graph &graph = getWorkspace().graph;
    build(graph, &mines, nullptr, nullptr, nullptr);
    const int cost = solve(graph, budget, Trace::All);
    if (cost < 0) return -1;
    DynamicBitset &flags = getWorkspace().flags;
    flags.resize(graph.cells);
    flags.clear();
    replay(graph, flags, moves);
    return cost;
}

Move Dom::first(const Position::State &position, const DynamicBitset &mines, int minimum) {
    Workspace::Graph &graph = getWorkspace().graph;
    build(graph, nullptr, &position, nullptr, &mines);
    const DynamicBitset &hidden = graph.frontier.hidden;
    if (solve(graph, minimum - position.clicks(), Trace::First) < 0) return {};
    // 与 replay 的栈顺序一致，先用最后入栈的已揭中心，否则启动第一个未揭中心。
    int center = -1;
    graph.chosen.forEachSetBit([&](int c) {
        if (!hidden.test(c)) center = c;
    });
    if (center >= 0) {
        int target = 0;
        const span<const int> near = graph.topology.adjacent(center);
        for (int i = 0; i < near.size; ++i)
            if (mines.test(near[i])) target |= 1 << i;
        graph.frontier.centers.set(center);
        return ClickPlans().chord(graph.topology, graph.frontier, position.flags, center, target).move;
    }
    if (graph.chosen.any()) {
        center = graph.chosen.firstSetBit();
        for (int n : graph.topology.adjacent(center))
            if (graph.zeros.test(n) && hidden.test(n)) return ClickPlans().open(n).move;
        return ClickPlans().open(center).move;
    }
    if (graph.zeros.any()) return ClickPlans().open(graph.zeros.firstSetBit()).move;
    graph.frontier.hidden.andNot(mines);
    return ClickPlans().open(graph.frontier.hidden.firstSetBit()).move;
}

void Dom::plan(const Position::State &position, const DynamicBitset &island, const DynamicBitset &mines, vector<Move> &moves) {
    moves.clear();
    Workspace::Graph &graph = getWorkspace().graph;
    build(graph, nullptr, &position, &island, &mines);
    if (solve(graph, -1, Trace::All) < 0) return;
    DynamicBitset &flags = getWorkspace().flags;
    flags = position.flags;
    replay(graph, flags, moves);
}

} // 命名空间 mss::thrp
