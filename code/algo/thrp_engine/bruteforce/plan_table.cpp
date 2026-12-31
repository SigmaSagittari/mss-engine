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
        int region, last, mark, order, local;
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
    struct Projection {
        Mask revealed, used, active, needed, starts;
    };
    vector<Projection> projection;
    struct Bucket { Mask opens, chords; };
    vector<Bucket> buckets;
};

MSS_NOINLINE PlanTable::Workspace &PlanTable::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

PlanTable::Result PlanTable::build(const Neighbors &neighbors, const signed char *digits, const vector<int> &hidden,
                                   const DynamicBitset &used, int optimum, int budget, Pool &pool) {
    using Coverage = Result::Coverage;
    const int count = neighbors.cellCount();
    Workspace &workspace = getWorkspace();
    vector<Workspace::Cell> &cells = workspace.cells;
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
        for (int n : neighbors.adjacent(c)) {
            if (!digits[c]) cells[n].single = false;
            if (digits[n] > 0 && ++cells[n].targets == 2) cells[n].center = true;
        }
    }

    const mss::size_t firstCell = pool.cells.data.size, firstPlan = pool.plans.data.size;
    const mss::size_t firstMask = pool.masks.size;
    Result result;
    result.coverage = Coverage::Complete;
    result.regions = pool.regions.push_back();
    vector<int> &region = workspace.region;
    // 以中心、未揭零区、共用的单开格和未付旗为顶点。不同分量的余击可直接相加。
    vector<int> &ends = workspace.ends;
    ends.clear();
    region.clear();
    for (int c = 0; c < count; ++c) {
        if (cells[c].region || !(cells[c].center || cells[c].single || (!digits[c] && cells[c].hidden))) continue;
        const int first = region.size;
        cells[c].region = ends.size + 1;
        region.push_back(c);
        for (int i = first; i < region.size; ++i) {
            int x = region[i];
            for (int n : neighbors.adjacent(x)) {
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
    // 零区边缘格可能既非中心也非独立单开，强制先开它要多付一击。
    result.borders = pool.borders.push_back();
    for (int i = 0; i < hidden.size; ++i) {
        int c = hidden[i];
        if (digits[c] >= 0 && !cells[c].region) pool.borders.push_back(result.borders, c);
    }
    const int slack = budget < 0 ? 2 * count : budget - optimum;
    return Cancellation::Check().dispatch([&]<bool Cancellable>(Cancellation *task) {
        for (int i = 0; i < ends.size; ++i) {
            int first = i ? ends[i - 1] : 0;
            span<const int> part{region.data + first, ends[i] - first};
            Pool::Region group{pool.cells.push_back(), pool.plans.push_back()};
            for (int j = 0; j < part.size; ++j) cells[part[j]].local = j;
            const int width = (part.size + 63) / 64;
            for (int c : part) {
                int flags = -1;
                if (cells[c].center) {
                    flags = pool.masks.size;
                    pool.masks.resize(flags + width);
                    std::fill_n(pool.masks.data + flags, width, std::uint64_t{});
                    for (int n : neighbors.adjacent(c))
                        if (cells[n].flag) {
                            int bit = cells[n].local;
                            pool.masks[flags + bit / 64] |= std::uint64_t{1} << (bit % 64);
                        }
                }
                pool.cells.push_back(group.cells, {c, flags});
            }
            vectorPool<Pool::Plan>::vector &plans = group.plans;
            int least = i + 1 == ends.size ? optimum : -1;
            Coverage coverage = enumerate<Cancellable>(task, neighbors, digits, least, slack, part, cells, pool, plans);
            if (coverage == Coverage::RootOptimum) result.coverage = coverage;
            if (coverage == Coverage::Unavailable) {
                pool.masks.size = firstMask;
                pool.borders.pop_back(result.borders);
                result.borders.count = 0;
                pool.cells.data.size = firstCell;
                pool.plans.data.size = firstPlan;
                pool.regions.pop_back(result.regions);
                result.regions.count = result.planCount = 0;
                result.coverage = Coverage::Unavailable;
                if constexpr (Cancellable)
                    if (task->cancelled()) result.coverage = Coverage::Unbuilt;
                return result;
            }
            // 仅方案真正使用的中心需要检查剩余目标。
            if (width == 1) {
                std::uint64_t centers = 0;
                for (Pool::Plan plan : pool.plans.span(plans)) centers |= pool.masks[plan.offset + 1];
                for (int j = 0; j < part.size; ++j)
                    if (!(centers & (std::uint64_t{1} << j))) pool.cells.data[group.cells.offset + j].flags = -1;
            }
            result.planCount += plans.count;
            optimum -= least;
            pool.regions.push_back(result.regions, group);
        }
        return result;
    });
}

template <bool Cancellable, class Cells>
PlanTable::Result::Coverage PlanTable::enumerate(Cancellation *task, const Neighbors &neighbors, const signed char *digits,
                                                int &least, int slack, span<const int> region, Cells &cells,
                                                Pool &pool, vectorPool<Pool::Plan>::vector &plans) {
    using Coverage = Result::Coverage;
    Workspace &workspace = getWorkspace();
    vector<int> &centers = workspace.centers, &singles = workspace.singles, &zeros = workspace.zeros;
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
    const int cols = neighbors.cols();
    int minCol = cols, maxCol = 0;
    for (int i = 0; i < count; ++i) {
        minCol = std::min(minCol, centers[i] % cols);
        maxCol = std::max(maxCol, centers[i] % cols);
    }
    if (count && maxCol - minCol > centers[count - 1] / cols - centers[0] / cols)
        std::sort(centers.data, centers.data + count, [&](int x, int y) {
            return x % cols == y % cols ? x < y : x % cols < y % cols;
        });
    vector<Workspace::Layer> &layers = workspace.layers;
    layers.resize(count);
    auto factors = [&](int i, auto visit) {
        int center = centers[i];
        if (cells[center].single) visit(cells[center]);
        for (int n : neighbors.adjacent(center))
            if (cells[n].single || cells[n].flag) visit(cells[n]);
    };
    for (int i = 0; i < count; ++i)
        factors(i, [&](Workspace::Cell &cell) { cell.last = i; });

    // 只给跨扫描位置的格子分配位。前沿太宽时放松部分因子，叶子仍按实际格号结算。
    for (int i = 0; i < count; ++i) cells[centers[i]].order = i + 1;
    using Mask = Workspace::Mask;
    vector<int> &selected = workspace.selected, &queue = workspace.queue;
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
    Workspace::Contacts &parts = workspace.components;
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
                for (int n : neighbors.adjacent(queue[i])) {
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
    vector<int> &bounds = workspace.bounds;
    FlatHashTable<Workspace::Key, int, Workspace::Hash> &sparse = workspace.sparse;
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
    vector<Mask> &masks = pool.masks;
    const int start = masks.size, width = (region.size + 63) / 64;
    int entries = 0;
    auto save = [&](int limit) {
        ++stamp;
        Pool::Plan plan{(int)masks.size, 0};
        masks.resize(plan.offset + 3 * width);
        std::fill_n(masks.data + plan.offset, 3 * width, Mask{});
        auto set = [&](int offset, int c) {
            const int bit = cells[c].local;
            masks[offset + bit / 64] |= Mask{1} << (bit % 64);
        };
        int cost = selected.size, length = selected.size;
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
                for (int n : neighbors.adjacent(c)) {
                    Workspace::Cell &cell = cells[n];
                    if (cell.mark == stamp || cell.region != cells[c].region) continue;
                    if (cell.selected) queue.push_back(n);
                    else if (cell.flag) {
                        set(plan.offset + 2 * width, n);
                        ++cost;
                        ++length;
                    }
                    cell.mark = stamp;
                }
            }
            if (!anchored) {
                ++cost;
                ++plan.seeds;
                length += 1 + queue.size;
                int offset = masks.size;
                masks.resize(offset + width);
                std::fill_n(masks.data + offset, width, Mask{});
                for (int j = 0; j < queue.size; ++j) set(offset, queue[j]);
            }
        }
        for (int i = 0; i < singles.size; ++i)
            if (cells[singles[i]].mark != stamp) {
                set(plan.offset, singles[i]);
                ++cost;
                ++length;
            }
        if (cost > limit) {
            masks.size = plan.offset;
            return;
        }
        for (int i = 0; i < selected.size; ++i) set(plan.offset + width, selected[i]);
        pool.plans.push_back(plans, plan);
        // 沿用原先按格号和启动块长度计的枚举额度，压缩存储不改变覆盖范围。
        entries += length;
        if (plans.count > planLimit || entries > 262144) stopped = true;
    };
    // 逆序合并后缀中心。即便允许任选所有未来双击，互不连通的启动分量仍须分别付费。
    vector<int> &parent = workspace.parent, &seen = workspace.seen, &labels = workspace.labels;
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
        for (int n : neighbors.adjacent(centers[i])) {
            int j = cells[n].order - 1;
            if (j <= i || cells[n].region != cells[centers[i]].region) continue;
            if (words == 1) layers[i].next |= Mask{1} << j;
            int r = find(j);
            if (r != i) --components;
            labels[r] = parent[r] = i;
        }
        layers[i].connected = components == 1;
    }
    FlatHashTable<Mask, Workspace::Transition> &transitions = workspace.transitions;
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
                for (int n : neighbors.adjacent(centers[i])) {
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
    FlatHashTable<Workspace::Key, Workspace::Entry, Workspace::Hash> &memo = workspace.memo;
    vector<Workspace::Choice> &tree = workspace.tree;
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
        const Workspace::Entry *entry = memo.find(key);
        if (entry && entry->failed > left) return 0;
        const int first = entry ? entry->first : 0;
        for (int k = first; k; k = tree[k].previous)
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
        node.previous = first;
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
        masks.size = start;
        entries = 0;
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
    if (least < 0) {
        least = floor;
        while (!collect(least)) {
            if (stopped) return Coverage::Unavailable;
            ++least;
        }
        if (!slack) return Coverage::Complete;
    }
    if (collect(least + slack)) return Coverage::Complete;
    if constexpr (Cancellable)
        if (task->cancelled()) return Coverage::Unavailable;
    if (slack && collect(least)) return Coverage::RootOptimum;
    return Coverage::Unavailable;
}

template <bool Estimate, bool Cancellable>
int PlanTable::scan(Cancellation *task, const Neighbors &neighbors, const signed char *digits, const DynamicBitset &revealed,
                    const DynamicBitset &used, const Result &result, const Pool &pool, Cost *costs) {
    using Mask = Workspace::Mask;
    const int infinity = 3 * neighbors.cellCount() + 1;
    Workspace &workspace = getWorkspace();
    vector<Workspace::Projection> &projections = workspace.projection;
    vector<Workspace::Bucket> &buckets = workspace.buckets;
    if constexpr (Estimate)
        for (int c : pool.borders.span(result.borders)) costs[c] = {infinity, infinity};
    int total = 0, checked = 0;
    for (const Pool::Region &region : pool.regions.span(result.regions)) {
        const Pool::Cell *cells = pool.cells.data.data + region.cells.offset;
        const int width = (region.cells.count + 63) / 64;
        Workspace::Projection local{};
        Workspace::Projection *projection = &local;
        if (width > 1) {
            projections.resize(width);
            projection = projections.data;
            std::fill_n(projection, width, Workspace::Projection{});
        }
        for (int i = 0; i < region.cells.count; ++i) {
            const int c = cells[i].id;
            const Mask bit = Mask{1} << (i % 64);
            Workspace::Projection &p = projection[i / 64];
            p.revealed |= Mask(revealed.test(c)) << (i % 64);
            p.used |= Mask(used.test(c)) << (i % 64);
            if (cells[i].flags >= 0)
                for (int n : neighbors.adjacent(c))
                    if (digits[n] >= 0 && !revealed.test(n)) {
                        p.active |= bit;
                        break;
                    }
            if constexpr (Estimate) costs[c] = {infinity, infinity};
        }
        int least = infinity, highest = 0;
        Workspace::Bucket *prices = nullptr;
        if constexpr (Estimate) {
            if (width == 1) {
                // 同价首招取并集，最后按费用递增逐格写一次。
                const int size = 2 * region.cells.count + 2;
                if (buckets.size < size) {
                    const int old = buckets.size;
                    buckets.resize(size);
                    std::fill_n(buckets.data + old, size - old, Workspace::Bucket{});
                }
                prices = buckets.data;
            }
        }
        auto price = [&](int word, Mask opens, Mask centers, int cost) {
            for (Mask bits = opens; bits; bits &= bits - 1) {
                Cost &v = costs[cells[word * 64 + std::countr_zero(bits)].id];
                v.open = std::min(v.open, cost);
            }
            while (centers) {
                int i = std::countr_zero(centers);
                Cost &v = costs[cells[word * 64 + i].id];
                const int extra = !((projection[word].revealed | opens) & (Mask{1} << i));
                v.chord = std::min(v.chord, cost + extra);
                centers &= centers - 1;
            }
        };
        for (Pool::Plan plan : pool.plans.span(region.plans)) {
            if constexpr (Cancellable)
                if (!(++checked & 255) && !task->running()) {
                    if (prices) buckets.clear();
                    return -1;
                }
            const Mask *data = pool.masks.data + plan.offset;
            if (width == 1) {
                const Workspace::Projection &p = projection[0];
                Mask centers = data[1] & p.active, flags = data[2], starts = 0;
                if (centers != data[1]) {
                    flags = 0;
                    for (Mask bits = centers; bits; bits &= bits - 1)
                        flags |= pool.masks[cells[std::countr_zero(bits)].flags];
                }
                int cost = CountBits()((data[0] & ~p.revealed) | centers | (flags & ~p.used));
                for (int i = 0; i < plan.seeds; ++i)
                    if (!(data[3 + i] & p.revealed)) {
                        ++cost;
                        starts |= data[3 + i];
                    }
                if constexpr (Estimate) {
                    prices[cost].opens |= data[0] | starts;
                    Mask ready = p.revealed | starts;
                    prices[cost].chords |= centers & ready;
                    prices[cost + 1].chords |= centers & ~ready;
                    highest = std::max(highest, cost + 1);
                }
                least = std::min(least, cost);
                continue;
            }
            // 启动块可跨字。任一字已揭就免去整块启动费，失活中心的邻旗也按全分量去重。
            int cost = 0;
            bool inactive = false;
            for (int w = 0; w < width; ++w) {
                Workspace::Projection &p = projection[w];
                p.starts = p.needed = 0;
                inactive |= (data[width + w] & ~p.active) != 0;
            }
            if (inactive)
                for (int w = 0; w < width; ++w)
                    for (Mask bits = data[width + w] & projection[w].active; bits; bits &= bits - 1) {
                        int offset = cells[64 * w + std::countr_zero(bits)].flags;
                        for (int j = 0; j < width; ++j) projection[j].needed |= pool.masks[offset + j];
                    }
            for (int w = 0; w < width; ++w) {
                const Workspace::Projection &p = projection[w];
                Mask flags = inactive ? p.needed : data[2 * width + w];
                cost += CountBits()((data[w] & ~p.revealed) | (data[width + w] & p.active) | (flags & ~p.used));
            }
            for (int i = 0; i < plan.seeds; ++i) {
                const Mask *block = data + (3 + i) * width;
                bool free = false;
                for (int w = 0; w < width; ++w) free |= (block[w] & projection[w].revealed) != 0;
                if (free) continue;
                ++cost;
                if constexpr (Estimate)
                    for (int w = 0; w < width; ++w) projection[w].starts |= block[w];
            }
            least = std::min(least, cost);
            if constexpr (Estimate)
                for (int w = 0; w < width; ++w)
                    price(w, data[w] | projection[w].starts, data[width + w] & projection[w].active, cost);
        }
        if constexpr (Estimate) {
            if (width == 1) {
                Mask opens = 0, chords = 0;
                for (int i = least; i <= highest; ++i) {
                    for (Mask bits = prices[i].opens & ~opens; bits; bits &= bits - 1)
                        costs[cells[std::countr_zero(bits)].id].open = i - least;
                    for (Mask bits = prices[i].chords & ~chords; bits; bits &= bits - 1)
                        costs[cells[std::countr_zero(bits)].id].chord = i - least;
                    opens |= prices[i].opens;
                    chords |= prices[i].chords;
                    prices[i] = {};
                }
            } else for (int i = 0; i < region.cells.count; ++i) {
                Cost &v = costs[cells[i].id];
                if (v.open != infinity) v.open -= least;
                if (v.chord != infinity) v.chord -= least;
            }
        }
        total += least;
    }
    return total;
}

int PlanTable::minimum(const Neighbors &neighbors, const signed char *digits, const DynamicBitset &revealed,
                       const DynamicBitset &used, const Result &result, const Pool &pool) {
    return Cancellation::Check().dispatch([&]<bool Cancellable>(Cancellation *task) {
        return scan<false, Cancellable>(task, neighbors, digits, revealed, used, result, pool, nullptr);
    });
}

void PlanTable::estimate(const Neighbors &neighbors, const signed char *digits, const DynamicBitset &revealed,
                         const DynamicBitset &used, const Result &result, const Pool &pool, Cost *costs) {
    Cancellation::Check().dispatch([&]<bool Cancellable>(Cancellation *task) {
        scan<true, Cancellable>(task, neighbors, digits, revealed, used, result, pool, costs);
    });
}

} // 命名空间 mss::thrp
