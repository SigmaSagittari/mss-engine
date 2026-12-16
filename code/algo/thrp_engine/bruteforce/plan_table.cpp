#include "algo/thrp_engine/bruteforce/plan_table.h"

#include <algorithm>
#include <bit>

#include "core/compiler.h"
#include "core/datastructure/flat_hashtable.h"
#include "core/datastructure/bit_mask.h"

namespace mss::thrp {

struct PlanTable::Workspace {
    using Mask = std::uint64_t;
    struct Cell {
        bool hidden, center, single, flag, selected;
        unsigned char targets;
        int region, last, mark, order;
        Mask bit;
    };
    struct Layer {
        Mask hit, flags, close, keep, next;
        mss::size_t offset;
        bool connected;
    };
    struct Choice { int next[2], plans, left, previous; };
    struct Key {
        Mask hit;
        int layer, contacts;
        bool operator==(const Key &) const = default;
    };
    struct Hash {
        Mask operator()(Key k) const {
            return splitmix64(k.hit ^ ((Mask)k.layer << 48) ^ ((Mask)k.contacts << 20));
        }
    };
    struct Signature { int first, size, next; };
    struct Transition { int next[2], fee[2], lower; };

    vector<Cell> cells;
    vector<Layer> layers;
    vector<int> bounds, labels, parent, seen;
    vector<Choice> tree;
    // failed 存失败预算加一，first 串联同一前沿在不同可行预算下的决策。
    struct Entry { int failed, first; };
    FlatHashTable<Key, Entry, Hash> memo;
    FlatHashTable<Key, int, Hash> sparse;
    FlatHashTable<Mask, Transition> transitions;

    // 一段连续多字位图对应一个待启动分量，按完整内容去重，编号 0 表示空集。
    struct Contacts {
        FlatHashTable<Mask, int> heads;
        vector<Mask> contacts, scratch;
        vector<Signature> signatures;

        int intern() {
            if (!scratch.size) return 0;
            Mask hash = scratch.size;
            for (int i = 0; i < scratch.size; ++i) hash = splitmix64(hash ^ scratch[i]);
            int &head = heads[hash];
            for (int id = head; id; id = signatures[id].next) {
                Signature s = signatures[id];
                if (s.size == scratch.size && std::equal(scratch.data, scratch.data + s.size, contacts.data + s.first)) return id;
            }
            signatures.push_back({(int)contacts.size, (int)scratch.size, head});
            for (int i = 0; i < scratch.size; ++i) contacts.push_back(scratch[i]);
            return head = signatures.size - 1;
        }
    } components;

    vector<int> region, ends, centers, singles, zeros, queue, selected;
    vector<int> active, marked;
    vector<unsigned char> productive;
    vector<unsigned> covers;
};

MSS_NOINLINE PlanTable::Workspace &PlanTable::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

PlanTable::Result PlanTable::build(const Topology &topology, const signed char *digits, const vector<int> &hidden,
                                   const DynamicBitset &used, int optimum, int budget, Pool &pool) {
    using Coverage = Result::Coverage;
    const int count = topology.cellCount();
    vector<Workspace::Cell> &cells = getWorkspace().cells;
    cells.resize(count);
    std::fill_n(cells.data, count, Workspace::Cell{});
    for (int i = 0; i < hidden.size; ++i) {
        int c = hidden[i];
        cells[c].hidden = true;
        cells[c].single = digits[c] > 0;
        cells[c].flag = digits[c] < 0 && !used.test(c);
    }
    for (int i = 0; i < hidden.size; ++i) {
        int c = hidden[i];
        if (digits[c] < 0) continue;
        for (int n : topology.adjacent(c)) {
            if (!digits[c]) cells[n].single = false;
            if (digits[n] > 0 && ++cells[n].targets == 2) cells[n].center = true;
        }
    }

    const mss::size_t firstCell = pool.cells.data.size, firstPlan = pool.plans.data.size;
    Result result;
    result.coverage = Coverage::Complete;
    result.regions = pool.regions.push_back();
    vector<int> &region = getWorkspace().region;
    // 以中心、未揭零区、共用的单开格和未付旗为顶点。不同分量的余击可直接相加。
    vector<int> &ends = getWorkspace().ends;
    ends.clear();
    region.clear();
    for (int c = 0; c < count; ++c) {
        if (cells[c].region || !(cells[c].center || cells[c].single || (!digits[c] && cells[c].hidden))) continue;
        const int first = region.size;
        cells[c].region = ends.size + 1;
        region.push_back(c);
        for (int i = first; i < region.size; ++i) {
            int x = region[i];
            for (int n : topology.adjacent(x)) {
                Workspace::Cell &y = cells[n];
                if (y.region) continue;
                if (!y.center && !(cells[x].center && (y.single || y.flag)) &&
                    !(!digits[n] && y.hidden && (cells[x].center || !digits[x]))) continue;
                y.region = cells[c].region;
                region.push_back(n);
            }
        }
        std::sort(region.data + first, region.data + region.size);
        ends.push_back(region.size);
    }
    const int slack = budget < 0 ? 2 * count : budget - optimum;
    return Cancellation::Check().dispatch([&]<bool Cancellable>(Cancellation *task) {
        for (int i = 0; i < ends.size; ++i) {
            int first = i ? ends[i - 1] : 0;
            span<const int> part{region.data + first, ends[i] - first};
            vectorPool<Pool::Plan>::vector plans = pool.plans.push_back();
            int least = i + 1 == ends.size ? optimum : -1;
            Coverage coverage = enumerate<Cancellable>(task, topology, digits, least, slack, part, cells, pool, plans);
            if (coverage == Coverage::RootOptimum) result.coverage = coverage;
            if (coverage == Coverage::Unavailable) {
                pool.cells.data.size = firstCell;
                pool.plans.data.size = firstPlan;
                pool.regions.pop_back(result.regions);
                result.regions.count = result.planCount = 0;
                result.coverage = Coverage::Unavailable;
                if constexpr (Cancellable)
                    if (task->cancelled()) result.coverage = Coverage::Unbuilt;
                return result;
            }
            result.planCount += plans.count;
            optimum -= least;
            pool.regions.push_back(result.regions, plans);
        }
        return result;
    });
}

template <bool Cancellable, class Cells>
PlanTable::Result::Coverage PlanTable::enumerate(Cancellation *task, const Topology &topology, const signed char *digits,
                                                int &least, int slack, span<const int> region, Cells &cells,
                                                Pool &pool, vectorPool<Pool::Plan>::vector &plans) {
    using Coverage = Result::Coverage;
    vector<int> &centers = getWorkspace().centers, &singles = getWorkspace().singles, &zeros = getWorkspace().zeros;
    centers.clear();
    singles.clear();
    zeros.clear();
    for (int i = 0; i < region.size; ++i) {
        int c = region[i];
        if (cells[c].center) centers.push_back(c);
        if (cells[c].single) singles.push_back(c);
        if (!digits[c]) zeros.push_back(c);
    }
    constexpr int planLimit = 8192;
    const int count = centers.size;
    const int cols = topology.cols();
    int minCol = cols, maxCol = 0;
    for (int i = 0; i < count; ++i) {
        minCol = std::min(minCol, centers[i] % cols);
        maxCol = std::max(maxCol, centers[i] % cols);
    }
    if (count && maxCol - minCol > centers[count - 1] / cols - centers[0] / cols)
        std::sort(centers.data, centers.data + count, [&](int x, int y) {
            return x % cols == y % cols ? x < y : x % cols < y % cols;
        });
    vector<Workspace::Layer> &layers = getWorkspace().layers;
    layers.resize(count);
    auto factors = [&](int i, auto visit) {
        int center = centers[i];
        if (cells[center].single) visit(cells[center]);
        for (int n : topology.adjacent(center))
            if (cells[n].single || cells[n].flag) visit(cells[n]);
    };
    for (int i = 0; i < count; ++i)
        factors(i, [&](Workspace::Cell &cell) { cell.last = i; });

    // 只给跨扫描位置的格子分配位。前沿太宽时放松部分因子，叶子仍按实际格号结算。
    for (int i = 0; i < count; ++i) cells[centers[i]].order = i + 1;
    using Mask = Workspace::Mask;
    vector<int> &selected = getWorkspace().selected, &queue = getWorkspace().queue;
    selected.clear();
    const int words = (count + 63) / 64;
    Mask live = 0;
    mss::size_t size = 0;
    int fixed = 0;

    for (int i = 0; i < count; ++i) {
        Workspace::Layer &layer = layers[i];
        layer = {};
        int width = std::bit_width(live);
        layer.offset = width <= 14 ? size : -1;
        if (layer.offset >= 0) size += 1 << width;
        Mask close = 0;
        factors(i, [&](Workspace::Cell &cell) {
            if (!cell.mark) {
                cell.mark = 1;
                if (~live) live |= cell.bit = Mask{1} << std::countr_one(live);
            }
            layer.hit |= cell.bit;
            if (cell.flag) layer.flags |= cell.bit;
            if (cell.last == i) {
                close |= cell.bit;
                if (cell.single) layer.close |= cell.bit;
            }
        });
        layer.keep = live &= ~close;
    }
    // 一个零区只引入一个必启动分量。已揭中心合成一个预付的分量。
    Workspace::Contacts &parts = getWorkspace().components;
    vector<Mask> &scratch = parts.scratch, &contacts = parts.contacts;
    parts.heads.clear();
    parts.heads.reserve(count);
    contacts.clear();
    parts.signatures.resize(1);
    parts.signatures[0] = {};
    scratch.clear();
    auto opening = [&](bool anchored) {
        int first = scratch.size;
        scratch.resize(first + words);
        for (int j = first; j < scratch.size; ++j) scratch[j] = 0;
        bool any = false;
        auto add = [&](int j) {
            if (j < 0) return;
            scratch[first + j / 64] |= Mask{1} << (j % 64);
            any = true;
        };
        if (anchored) {
            for (int i = 0; i < count; ++i)
                if (!cells[centers[i]].hidden) add(i);
        } else {
            for (int i = 0; i < queue.size; ++i)
                for (int n : topology.adjacent(queue[i])) {
                    if (!digits[n] && cells[n].hidden && !cells[n].selected) {
                        cells[n].selected = true;
                        queue.push_back(n);
                    }
                    add(cells[n].order - 1);
                }
        }
        if (!any) scratch.size = first;
        if (anchored && any) --fixed;
        if (!anchored && !any) ++fixed;
    };
    for (int i = 0; i < zeros.size; ++i) {
        int c = zeros[i];
        if (cells[c].selected) continue;
        cells[c].selected = true;
        queue.clear();
        queue.push_back(c);
        opening(false);
    }
    opening(true);
    const int root = parts.intern();
    for (int i = 0; i < singles.size; ++i) fixed += !cells[singles[i]].mark;
    vector<int> &bounds = getWorkspace().bounds;
    FlatHashTable<Workspace::Key, int, Workspace::Hash> &sparse = getWorkspace().sparse;
    bounds.resize(size);
    std::fill_n(bounds.data, size, -1);
    sparse.clear();
    int visits = 0;
    bool stopped = false;
    auto lower = [&](auto &self, int i, Mask hit) -> int {
        if (i == count || stopped) return 0;
        const Workspace::Layer &l = layers[i];
        if (l.offset >= 0) {
            if (bounds[l.offset + hit] >= 0) return bounds[l.offset + hit];
        } else if (int *cost = sparse.find({hit, i, 0})) return *cost;
        if constexpr (Cancellable)
            if (!(visits & 1023) && !task->running()) stopped = true;
        if (++visits > 300000) stopped = true;
        Mask next = hit | l.hit;
        int cost = std::min(CountBits()(l.close & ~hit) + self(self, i + 1, hit & l.keep),
                            1 + CountBits()(l.flags & ~hit) + self(self, i + 1, next & l.keep));
        if (l.offset >= 0) bounds[l.offset + hit] = cost;
        else sparse.emplace({hit, i, 0}, cost);
        return cost;
    };
    int floor = lower(lower, 0, 0) + fixed + (root != 0);
    if (stopped) return Coverage::Unavailable;
    int stamp = 1;
    const mss::size_t start = pool.cells.data.size;
    vector<int> &active = getWorkspace().active;
    auto save = [&](int limit) {
        ++stamp;
        Pool::Plan plan{};
        plan.seeds = pool.cells.push_back();
        int cost = selected.size;
        active.clear();
        // 每个不含已揭中心的连通块都要单开一次，块中任意中心或零格均可启动。
        for (int i = 0; i < selected.size + zeros.size; ++i) {
            int x = i < selected.size ? selected[i] : zeros[i - selected.size];
            if (cells[x].mark == stamp) continue;
            cells[x].mark = stamp;
            queue.clear();
            queue.push_back(x);
            bool anchored = false;
            for (int j = 0; j < queue.size; ++j) {
                int c = queue[j];
                anchored |= !cells[c].hidden;
                for (int n : topology.adjacent(c)) {
                    Workspace::Cell &cell = cells[n];
                    if (cell.mark == stamp || cell.region != cells[c].region) continue;
                    if (cell.selected) queue.push_back(n);
                    else if (cell.flag) active.push_back(n);
                    cell.mark = stamp;
                }
            }
            if (!anchored) {
                ++cost;
                pool.cells.push_back(plan.seeds, queue.size);
                for (int j = 0; j < queue.size; ++j)
                    pool.cells.push_back(plan.seeds, queue[j]);
            }
        }
        plan.flags = pool.cells.push_back();
        for (int i = 0; i < active.size; ++i) pool.cells.push_back(plan.flags, active[i]);
        plan.singles = pool.cells.push_back();
        for (int i = 0; i < singles.size; ++i)
            if (cells[singles[i]].mark != stamp) pool.cells.push_back(plan.singles, singles[i]);
        cost += plan.flags.count + plan.singles.count;
        if (cost > limit) {
            pool.cells.pop_back(plan.seeds);
            return;
        }
        plan.centers = pool.cells.push_back();
        for (int i = 0; i < selected.size; ++i)
            pool.cells.push_back(plan.centers, selected[i]);
        pool.plans.push_back(plans, plan);
        if (plans.count > planLimit || pool.cells.data.size - start > 262144) stopped = true;
    };
    // 逆序合并后缀中心。即便允许任选所有未来双击，互不连通的启动分量仍须分别付费。
    vector<int> &parent = getWorkspace().parent, &seen = getWorkspace().seen, &labels = getWorkspace().labels;
    parent.resize(count);
    seen.resize(count);
    labels.resize(count);
    auto find = [&](int x) {
        while (parent[x] != x) x = parent[x] = parent[parent[x]];
        return x;
    };
    int components = 0;
    for (int i = count - 1; i >= 0; --i) {
        ++components;
        labels[i] = parent[i] = i;
        for (int n : topology.adjacent(centers[i])) {
            int j = cells[n].order - 1;
            if (j <= i || cells[n].region != cells[centers[i]].region) continue;
            if (words == 1) layers[i].next |= Mask{1} << j;
            int r = find(j);
            if (r != i) --components;
            labels[r] = parent[r] = i;
        }
        layers[i].connected = components == 1;
    }
    FlatHashTable<Mask, Workspace::Transition> &transitions = getWorkspace().transitions;
    transitions.clear();
    transitions.reserve(count * 4);
    auto advance = [&](int i, int id) {
        Mask key = ((Mask)i << 32) | id;
        if (const Workspace::Transition *cached = transitions.find(key)) return *cached;
        Workspace::Signature s = parts.signatures[id];
        Workspace::Transition out{};
        int word = i / 64;
        Mask bit = Mask{1} << (i % 64);
        if (s.size && (s.size == words || layers[i].connected)) out.lower = 1;
        else if (s.size) {
            // 合并树上父编号就是该边进入后缀的层号。
            for (int j = i; j < count; ++j) {
                seen[j] = 0;
                parent[j] = labels[j] < i ? j : labels[j];
            }
            for (int k = 0; k < s.size; k += words) {
                int a = -1;
                for (int j = word; j < words; ++j)
                    for (Mask bits = contacts[s.first + k + j]; bits; bits &= bits - 1) {
                        int b = find(j * 64 + std::countr_zero(bits));
                        if (a < 0) a = b;
                        else parent[b] = a;
                    }
            }
            for (int k = 0; k < s.size; k += words) {
                int j = word;
                while (!contacts[s.first + k + j]) ++j;
                int a = find(j * 64 + std::countr_zero(contacts[s.first + k + j]));
                if (!seen[a]) {
                    ++out.lower;
                    seen[a] = 1;
                }
            }
        }
        for (int take = 0; take < 2; ++take) {
            scratch.resize(s.size + take * words);
            int end = take * words;
            if (take && words == 1) scratch[0] = layers[i].next;
            else if (take) {
                std::fill_n(scratch.data, words, 0);
                for (int n : topology.adjacent(centers[i])) {
                    int j = cells[n].order - 1;
                    if (j > i && cells[n].region == cells[centers[i]].region)
                        scratch[j / 64] |= Mask{1} << (j % 64);
                }
            }
            for (int k = 0; k < s.size; k += words) {
                const Mask *part = contacts.data + s.first + k;
                bool merge = take && (part[word] & bit);
                if (words == 1) {
                    Mask rest = *part & ~bit;
                    if (merge) scratch[0] |= rest;
                    else if (rest) scratch[end++] = rest;
                    else ++out.fee[take];
                    continue;
                }
                Mask any = 0;
                for (int j = 0; j < words; ++j) {
                    Mask rest = j == word ? part[j] & ~bit : part[j];
                    if (merge) scratch[j] |= rest;
                    else scratch[end + j] = rest;
                    any |= rest;
                }
                if (!merge) {
                    if (any) end += words;
                    else ++out.fee[take];
                }
            }
            if (take && std::all_of(scratch.data, scratch.data + words, [](Mask m) { return !m; })) {
                ++out.fee[take];
                end -= words;
                std::copy_n(scratch.data + end, words, scratch.data);
            }
            scratch.size = end;
            out.next[take] = parts.intern();
        }
        transitions.emplace(key, out);
        return out;
    };
    FlatHashTable<Workspace::Key, Workspace::Entry, Workspace::Hash> &memo = getWorkspace().memo;
    vector<Workspace::Choice> &tree = getWorkspace().tree;
    memo.clear();
    memo.reserve(count * 8);
    tree.resize(2);
    tree[0] = {};
    tree[1] = {{}, 1, 0, 0};
    auto decide = [&](auto &self, int i, Mask hit, int id, int left) -> int {
        if (left < 0 || stopped) return 0;
        if (i == count) return 1;
        const Workspace::Layer &l = layers[i];
        int minimum = l.offset >= 0 ? bounds[l.offset + hit] : lower(lower, i, hit);
        // 尚有待启动分量时至少再付一击。
        if (minimum + (id != 0) > left) return 0;
        Mask covered = hit | l.hit;
        Workspace::Key key{hit, i, id};
        const Workspace::Entry entry = memo[key];
        if (entry.failed > left) return 0;
        for (int k = entry.first; k; k = tree[k].previous)
            if (tree[k].left == left) return k;
        if constexpr (Cancellable)
            if (!(visits & 511) && !task->running()) stopped = true;
        if (++visits > 250000) stopped = true;
        if (stopped) return 0;
        const Workspace::Transition step = advance(i, id);
        Workspace::Choice node{};
        if (minimum + step.lower <= left) {
            node.next[0] = self(self, i + 1, hit & l.keep, step.next[0], left - CountBits()(l.close & ~hit) - step.fee[0]);
            node.plans = tree[node.next[0]].plans;
            if (node.plans <= planLimit) {
                node.next[1] = self(self, i + 1, covered & l.keep, step.next[1], left - 1 - CountBits()(l.flags & ~hit) - step.fee[1]);
                node.plans += tree[node.next[1]].plans;
            }
        }
        if (stopped) return 0;
        if (!node.plans) {
            memo[key].failed = left + 1;
            return 0;
        }
        node.plans = std::min(node.plans, planLimit + 1);
        node.left = left;
        node.previous = entry.first;
        tree.push_back(node);
        memo[key].first = tree.size - 1;
        return tree.size - 1;
    };
    auto emit = [&](auto &self, int i, int id, int limit) -> void {
        if (!id || stopped) return;
        if (id == 1) {
            if constexpr (Cancellable)
                if (!(plans.count & 63) && !task->running()) { stopped = true; return; }
            save(limit);
            return;
        }
        const Workspace::Choice &node = tree[id];
        self(self, i + 1, node.next[0], limit);
        if (node.next[1]) {
            int c = centers[i];
            selected.push_back(c);
            cells[c].selected = true;
            self(self, i + 1, node.next[1], limit);
            cells[c].selected = false;
            --selected.size;
        }
    };
    auto reset = [&] {
        plans.count = 0;
        pool.plans.pop_back(plans);
        pool.cells.data.size = start;
        visits = 0;
        stopped = false;
    };
    auto collect = [&](int limit) {
        reset();
        int path = decide(decide, 0, 0, root, limit - fixed);
        if (tree[path].plans > planLimit) stopped = true;
        if (!stopped) emit(emit, 0, path, limit);
        return !stopped && plans.count;
    };
    // 单开、启动和新旗各占不同格，另计每个双击。预算覆盖该上界时，全部中心子集都可行。
    const bool allFit = slack >= region.size + count;
    const bool overflow = allFit && count >= std::bit_width((unsigned)planLimit);
    if (least < 0) {
        least = floor;
        while (!collect(least)) {
            if (stopped) return Coverage::Unavailable;
            ++least;
        }
        if (!slack) return Coverage::Complete;
        if (overflow) return Coverage::RootOptimum;
    }
    if (allFit && !overflow) {
        // 全子集数已证明不超过表容量。末次双击若只能多揭一格，可等价换成单开。
        // 从末招反推可用子集；同一格在更早的中心已揭开或已被覆盖时，不再算作新目标。
        vector<unsigned char> &productive = getWorkspace().productive;
        vector<unsigned> &covers = getWorkspace().covers;
        productive.resize(1 << count);
        covers.resize(topology.cellCount());
        std::fill_n(covers.data, covers.size, 0);
        for (int i = 0; i < count; ++i) {
            covers[centers[i]] |= 1u << i;
            for (int n : topology.adjacent(centers[i])) covers[n] |= 1u << i;
        }
        reset();
        for (int mask = 0; mask < productive.size; ++mask) {
            if constexpr (Cancellable)
                if (!(mask & 63) && !task->running()) return Coverage::Unavailable;
            productive[mask] = !mask;
            for (int bits = mask; bits && !productive[mask]; bits &= bits - 1) {
                int i = std::countr_zero((unsigned)bits), before = mask ^ (1 << i);
                if (!productive[before]) continue;
                int fresh = 0;
                for (int n : topology.adjacent(centers[i]))
                    fresh += cells[n].hidden && digits[n] >= 0 && !(covers[n] & before);
                productive[mask] = fresh >= 2;
            }
            if (!productive[mask]) continue;
            for (int bits = mask; bits; bits &= bits - 1) {
                int c = centers[std::countr_zero((unsigned)bits)];
                selected.push_back(c);
                cells[c].selected = true;
            }
            save(least + slack);
            while (selected.size) cells[selected[--selected.size]].selected = false;
            if (stopped) break;
        }
        if (!stopped) return Coverage::Complete;
    } else if (!overflow && collect(least + slack)) return Coverage::Complete;
    if constexpr (Cancellable)
        if (task->cancelled()) return Coverage::Unavailable;
    if (slack && collect(least)) return Coverage::RootOptimum;
    return Coverage::Unavailable;
}

template <bool Estimate, bool Cancellable>
int PlanTable::scan(Cancellation *task, const Topology &topology, const signed char *digits, const DynamicBitset &revealed,
                    const DynamicBitset &used, const Result &result, const Pool &pool, Cost *costs) {
    const int count = topology.cellCount(), infinity = 3 * count + 1;
    vector<int> &active = getWorkspace().active, &marked = getWorkspace().marked;
    vector<int> &touched = getWorkspace().queue;
    active.resize(count);
    marked.resize(count);
    std::fill_n(active.data, count, -1);
    std::fill_n(marked.data, count, 0);
    if constexpr (Estimate) std::fill_n(costs, count, Cost{infinity, infinity});
    int total = 0, stamp = 0;
    for (vectorPool<Pool::Plan>::vector part : pool.regions.span(result.regions)) {
        int least = infinity;
        touched.clear();
        for (const Pool::Plan &plan : pool.plans.span(part)) {
            int cost = 0;
            ++stamp;
            if constexpr (Cancellable)
                if (!(stamp & 255) && !task->running()) return -1;
            for (int c : pool.cells.span(plan.singles))
                cost += !revealed.test(c);
            for (int i = plan.seeds.offset; i < plan.seeds.offset + plan.seeds.count;) {
                int length = pool.cells.data[i++];
                bool free = false;
                for (int j = i; j < i + length; ++j)
                    free |= revealed.test(pool.cells.data[j]);
                if (!free) {
                    ++cost;
                    if constexpr (Estimate)
                        for (int j = i; j < i + length; ++j)
                            marked[pool.cells.data[j]] = stamp;
                }
                i += length;
            }
            int chords = 0;
            for (int c : pool.cells.span(plan.centers)) {
                if (active[c] < 0) {
                    active[c] = 0;
                    for (int n : topology.adjacent(c))
                        if (digits[n] >= 0 && !revealed.test(n)) {
                            active[c] = 1;
                            break;
                        }
                }
                chords += active[c];
            }
            cost += chords;
            if (chords == plan.centers.count) {
                for (int c : pool.cells.span(plan.flags)) cost += !used.test(c);
            } else {
                // 已经没有目标的中心不再付费。只对其余中心的未付旗去重。
                for (int c : pool.cells.span(plan.centers))
                    if (active[c])
                        for (int n : topology.adjacent(c))
                            if (digits[n] < 0 && !used.test(n) && marked[n] != stamp) {
                                marked[n] = stamp;
                                ++cost;
                            }
            }
            least = std::min(least, cost);
            if constexpr (Estimate) {
                auto touch = [&](int c) {
                    if (costs[c].open == infinity && costs[c].chord == infinity) touched.push_back(c);
                };
                for (int c : pool.cells.span(plan.singles)) {
                    touch(c);
                    costs[c].open = std::min(costs[c].open, cost);
                }
                for (int i = plan.seeds.offset; i < plan.seeds.offset + plan.seeds.count;) {
                    int length = pool.cells.data[i++];
                    if (marked[pool.cells.data[i]] == stamp)
                        for (int j = i; j < i + length; ++j) {
                            int c = pool.cells.data[j];
                            touch(c);
                            costs[c].open = std::min(costs[c].open, cost);
                        }
                    i += length;
                }
                for (int c : pool.cells.span(plan.centers))
                    if (active[c]) {
                        touch(c);
                        // 隐藏中心若已能免费启动，强制先开它才会多付一击。
                        int extra = !revealed.test(c) && marked[c] != stamp;
                        costs[c].chord = std::min(costs[c].chord, cost + extra);
                    }
            }
        }
        if constexpr (Estimate)
            for (int i = 0; i < touched.size; ++i) {
                Cost &cost = costs[touched[i]];
                cost.open -= least;
                cost.chord -= least;
            }
        total += least;
    }
    return total;
}

int PlanTable::minimum(const Topology &topology, const signed char *digits, const DynamicBitset &revealed,
                       const DynamicBitset &used, const Result &result, const Pool &pool) {
    return Cancellation::Check().dispatch([&]<bool Cancellable>(Cancellation *task) {
        return scan<false, Cancellable>(task, topology, digits, revealed, used, result, pool, nullptr);
    });
}

void PlanTable::estimate(const Topology &topology, const signed char *digits, const DynamicBitset &revealed,
                         const DynamicBitset &used, const Result &result, const Pool &pool, Cost *costs) {
    Cancellation::Check().dispatch([&]<bool Cancellable>(Cancellation *task) {
        scan<true, Cancellable>(task, topology, digits, revealed, used, result, pool, costs);
    });
}

} // 命名空间 mss::thrp
