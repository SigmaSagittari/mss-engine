#include "algo/thrp_engine/bruteforce/plan_table.h"

#include <algorithm>
#include <bit>

#include "core/compiler.h"
#include "core/datastructure/bit_mask.h"

namespace mss::thrp {

struct PlanTable::Workspace {
    struct Cell {
        bool hidden, center, single, flag, selected;
        unsigned char targets;
        int region, last, mark, order;
        unsigned bit;
    };
    struct Layer {
        unsigned hit, flags, close, keep;
        int offset;
        unsigned long long neighbors;
        bool anchored;
    };
    struct Bound {
        int pass, take, failed;
        unsigned long long contact;
    };

    vector<Cell> cells;
    vector<Layer> layers;
    vector<unsigned char> known;
    vector<Bound> bounds;
    vector<unsigned long long> contacts;
    vector<int> region, ends, centers, singles, zeros, queue, selected;
    vector<int> active, marked;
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
        if (cells[c].center || !digits[c]) centers.push_back(c);
        if (cells[c].single) singles.push_back(c);
        if (!digits[c]) zeros.push_back(c);
    }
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
        if (!digits[center]) return;
        if (cells[center].single) visit(cells[center]);
        for (int n : topology.adjacent(center))
            if (cells[n].single || cells[n].flag) visit(cells[n]);
    };
    for (int i = 0; i < count; ++i)
        factors(i, [&](Workspace::Cell &cell) { cell.last = i; });

    // 只给跨扫描位置的格子分配位。前沿太宽时放松部分因子，叶子仍按实际格号结算。
    for (int i = 0; i < count; ++i) cells[centers[i]].order = i + 1;
    bool full = true;
    unsigned live = 0;
    int size = 0;
    for (int i = 0; i < count; ++i) {
        Workspace::Layer &layer = layers[i];
        int c = centers[i];
        layer = {0, 0, 0, 0, size, 0, !cells[c].hidden};
        for (int n : topology.adjacent(c)) {
            if (!cells[n].order || cells[n].region != cells[c].region) continue;
            int delta = cells[n].order - (i + 1);
            if (delta > 64 || delta < -64) {
                layer.anchored = true;
                full = false;
            } else if (delta > 0) layer.neighbors |= 1ULL << (delta - 1);
        }
        size += 1 << std::bit_width(live);
        // 超出前沿表的存储预算时，后缀只计算中心费和启动费。
        if (size >= (1 << 20)) {
            full = false;
            live = 0;
            continue;
        }
        unsigned close = 0;
        factors(i, [&](Workspace::Cell &cell) {
            if (!cell.mark) {
                cell.mark = 1;
                if (live != (1u << 18) - 1) {
                    cell.bit = 1u << std::countr_one(live);
                    live |= cell.bit;
                } else full = false;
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
    vector<Workspace::Bound> &bounds = getWorkspace().bounds;
    bounds.resize(size);
    vector<unsigned char> &known = getWorkspace().known;
    known.resize(size);
    std::fill_n(known.data, size, 0);
    int visits = 0;
    bool stopped = false;
    // 暂不计启动费，记录每条边到终点的下界。枚举时只沿预算允许的边走。
    auto lower = [&](auto &self, int i, unsigned hit) -> int {
        if (i == count || stopped) return 0;
        const Workspace::Layer &layer = layers[i];
        Workspace::Bound &bound = bounds[layer.offset + hit];
        if (!known[layer.offset + hit]) {
            known[layer.offset + hit] = 1;
            bound.failed = -1;
            if constexpr (Cancellable)
                if (!(visits & 1023) && !task->running()) stopped = true;
            if (++visits > 300000) stopped = true;
            unsigned next = hit | layer.hit;
            bound.pass = CountBits()(layer.close & ~hit) + self(self, i + 1, hit & layer.keep);
            bound.take = (digits[centers[i]] != 0) + CountBits()((layer.flags & ~hit) | (layer.close & ~next)) + self(self, i + 1, next & layer.keep);
        }
        return std::min(bound.pass, bound.take);
    };
    int floor = lower(lower, 0, 0);
    if (stopped) return Coverage::Unavailable;

    vector<int> &selected = getWorkspace().selected, &queue = getWorkspace().queue;
    selected.clear();
    for (int i = 0; i < zeros.size; ++i) cells[zeros[i]].selected = true;
    int stamp = 1;
    const mss::size_t start = pool.cells.data.size;
    auto save = [&](int limit) {
        ++stamp;
        Pool::Plan plan{};
        plan.seeds = pool.cells.push_back();
        int cost = selected.size;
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
                for (int n : topology.adjacent(c))
                    if (cells[n].selected && cells[n].mark != stamp) {
                        cells[n].mark = stamp;
                        queue.push_back(n);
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
        for (int i = 0; i < selected.size; ++i)
            for (int n : topology.adjacent(selected[i])) {
                if ((!cells[n].single && !cells[n].flag) || cells[n].mark == stamp) continue;
                cells[n].mark = stamp;
                if (cells[n].flag) pool.cells.push_back(plan.flags, n);
            }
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
        if (plans.count > 8192 || pool.cells.data.size - start > 262144) stopped = true;
    };
    // 第 0 项合并所有已启动分量，其余项分别记录仍可接触的未来中心。
    // 相对距离超过一字的边只放松启动下界，不影响最终连通性核算。
    vector<unsigned long long> &contacts = getWorkspace().contacts;
    // 跨越当前位置的边只来自前一字范围内的中心，每个中心至多属于一个分量。
    int stride = std::min(count, 64) + 2;
    contacts.resize(((mss::size_t)count + 1) * stride);
    contacts[0] = 0;
    auto visit = [&](auto &self, int i, unsigned hit, int left, int limit, int groups) -> void {
        if (stopped || left < 0) return;
        if constexpr (Cancellable)
            if (!(visits & 511) && !task->running()) stopped = true;
        if (++visits > 250000) stopped = true;
        if (i == count) {
            save(limit);
            return;
        }
        const Workspace::Layer &layer = layers[i];
        Workspace::Bound &bound = bounds[layer.offset + hit];
        if (std::min(bound.pass, bound.take) > left) return;
        unsigned long long *from = contacts.data + i * stride, *to = from + stride;
        // 相同覆盖和连通前沿下，已失败的预算可以排除更小的预算。
        unsigned long long signature = 1;
        if (groups <= 6 && full) {
            for (int j = 0; j < groups; ++j) {
                if (from[j] >= 1024) {
                    signature = 0;
                    break;
                }
                signature = (signature << 10) | from[j];
            }
            if (signature && bound.failed >= left && signature == bound.contact) return;
        } else signature = 0;
        int before = plans.count, budget = left;
        int c = centers[i];
        if (digits[c] && bound.pass <= left) {
            int next = 1;
            to[0] = from[0] >> 1;
            for (int j = 1; j < groups; ++j)
                if (from[j] >> 1) to[next++] = from[j] >> 1;
            self(self, i + 1, hit & layer.keep, left - CountBits()(layer.close & ~hit) - (groups - next), limit, next);
        }
        if (bound.take <= left) {
            unsigned long long join = layer.neighbors;
            int groupsLeft = 1;
            to[0] = from[0] >> 1;
            for (int j = 1; j < groups; ++j) {
                if (from[j] & 1) join |= from[j] >> 1;
                else to[groupsLeft++] = from[j] >> 1;
            }
            if (layer.anchored || (from[0] & 1)) to[0] |= join;
            else if (join) to[groupsLeft++] = join;
            else --left;
            if (digits[c]) {
                selected.push_back(c);
                cells[c].selected = true;
                --left;
            }
            unsigned next = hit | layer.hit;
            self(self, i + 1, next & layer.keep, left - CountBits()((layer.flags & ~hit) | (layer.close & ~next)), limit, groupsLeft);
            if (digits[c]) {
                cells[c].selected = false;
                --selected.size;
            }
        }
        if (signature && before == plans.count && !stopped) {
            bound.failed = budget;
            bound.contact = signature;
        }
    };
    auto collect = [&](int limit) {
        plans.count = 0;
        pool.plans.pop_back(plans);
        pool.cells.data.size = start;
        visits = 0;
        stopped = false;
        visit(visit, 0, 0, limit, limit, 1);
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
