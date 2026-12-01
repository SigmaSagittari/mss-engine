#include "algo/thrp_engine/bruteforce/click_plans.h"

#include <algorithm>
#include <bit>

#include "core/compiler.h"
#include "core/datastructure/flat_hashtable.h"

namespace mss {

template <int Words> struct ThrPClickPlans::Pool<Words>::Plan {
    ThrPCells<Words> chords;
    ThrPCells<Words> flags;
    ThrPCells<Words> independent;
    vectorPool<ThrPCells<Words>>::vector components;
};

template <int Words> struct ThrPClickPlans::Cost {
    int clicks;
    ThrPCells<Words> opens, chords;
};

template <int Words> struct ThrPClickPlans::Workspace {
    static constexpr int maxCenters = Estimate<Words>::maxCenters;

    struct Factors {
        std::uint64_t hits, flags, close, keep;
        int dense;
    };

    using Mask = std::uint64_t;
    struct Geometry {
        std::uint32_t next[2];
        int cost[2];
        int startups;
    };
    struct MemoKey {
        Mask hits;
        std::uint32_t geometry;
        int limit;
        bool operator==(const MemoKey &) const = default;
    };
    struct MemoHash {
        std::size_t operator()(const MemoKey &key) const {
            return splitmix64(key.hits ^ (key.geometry * 0x9e3779b97f4a7c15ULL) ^ (unsigned)key.limit);
        }
    };
    struct Choice {
        std::uint32_t next[2];
        int plans;
    };

    struct Build {
        struct Factor { Mask members; bool flag; };
        struct Opening { Mask scope; int next; };

        // 危险：省去整盘清零。build 最先填有效格的 index，再依次写入 center、factors、openings 的有效前缀；
        // bits 对应的因子首次进入扫描时写入，仅在该因子有效时读取。
        int center[Words * 64], index[Words * 64];
        Factor factors[Words * 64];
        Opening openings[Words * 64];
        Mask bits[Words * 64];
    } build;

    // 危险：省去逐格清零，estimate 首次遇到对应中心时写入，仅读取本次 chordMask 置位的格。
    std::uint16_t chordScratch[Words * 64];
    // 危险：build 按扫描位置填入尚未处理的中心标签，仅本次扫描范围有效。
    Mask label[maxCenters][maxCenters];
    vectorPool<Mask> contacts;
    vector<vectorPool<Mask>::vector> geometries;
    FlatHashTable<std::uint64_t, std::uint32_t> byContacts;
    FlatHashTable<std::uint64_t, Geometry> transitions[maxCenters];
    FlatHashTable<MemoKey, std::uint32_t, MemoHash> nodes[maxCenters];
    FlatHashTable<MemoKey, int, MemoHash> failures[maxCenters];
    vector<Choice> choices;
    vector<Mask> rootChoices, projectedChoices;
    vector<std::uint16_t> dense;
    FlatHashTable<std::uint64_t, int> sparse[maxCenters];
};

template <int Words> MSS_NOINLINE ThrPClickPlans::Workspace<Words> &ThrPClickPlans::getWorkspace() {
    static thread_local Workspace<Words> workspace;
    return workspace;
}

template <int Words> ThrPCells<Words> ThrPClickPlans::activeChords(const ThrPCells<Words> &hidden, const ThrPCells<Words> *adjacent) {
    ThrPCells<Words> active = hidden;
    hidden.forEachSetBit([&](int cell) { active |= adjacent[cell]; });
    return active;
}

template <int Words>
ThrPClickPlans::Cost<Words> ThrPClickPlans::measure(const typename Pool<Words>::Plan &plan, span<const ThrPCells<Words>> components,
                                                    const ThrPCells<Words> &hidden, const ThrPCells<Words> &active, const ThrPCells<Words> &revealed,
                                                    const ThrPCells<Words> &missing, const ThrPCells<Words> *adjacent) {
    Cost<Words> result{(plan.independent & hidden).popcount(), plan.independent, plan.chords & active};
    for (const ThrPCells<Words> &component : components) {
        if ((component & revealed).any()) continue;
        result.opens |= component;
        ++result.clicks;
    }
    ThrPCells<Words> needed = plan.flags & missing;
    if (needed.any() && result.chords != plan.chords) {
        needed = {};
        result.chords.forEachSetBit([&](int center) { needed |= adjacent[center] & missing; });
    }
    result.clicks += result.chords.popcount() + needed.popcount();
    return result;
}

template <int Words> void ThrPClickPlans::Pool<Words>::clear() {
    plans.data.size = components.data.size = regions.data.size = 0;
}

template <int Words>
ThrPClickPlans::Result<Words> ThrPClickPlans::build(const ThrPGeometry<Words> &geometry, const ThrPStrategyBoard<Words> &layout,
                                                  const ThrPView<Words> &root, int optimum, int budget, Pool<Words> &pool) {
    using Plan = typename Pool<Words>::Plan;
    using Plans = typename Pool<Words>::Plans;
    using Mask = std::uint64_t;
    const int cells = geometry.board.cells;
    constexpr int capacity = Estimate<Words>::maxCenters;
    const ThrPCells<Words> *adjacent = geometry.adjacent;
    const ThrPCells<Words> safe = ThrPCells<Words>(cells) & ~layout.mines;
    const ThrPCells<Words> hidden = safe & ~root.revealed;
    const ThrPCells<Words> wrong = safe & root.flags;
    const ThrPCells<Words> uncoveredZeros = layout.zeros & hidden;
    vectorPool<Plan> &plans = pool.plans;
    vectorPool<ThrPCells<Words>> &components = pool.components;
    Result<Words> result{Coverage::Unavailable, pool.regions.push_back()};

    auto expand = [&](const ThrPCells<Words> &set) {
        ThrPCells<Words> neighbors;
        set.forEachSetBit([&](int cell) { neighbors |= adjacent[cell]; });
        return neighbors;
    };
    auto connected = [&](ThrPCells<Words> &pending) {
        ThrPCells<Words> component, frontier;
        frontier.set(pending.firstSetBit());
        do {
            pending &= ~frontier;
            component |= frontier;
            frontier = expand(frontier) & pending;
        } while (frontier.any());
        return component;
    };

    const ThrPCells<Words> zeroBoundary = expand(layout.zeros);
    if ((wrong & (layout.zeros | zeroBoundary)).any() || (expand(layout.zeros & root.revealed) & hidden).any()) return result;
    const ThrPCells<Words> independent = hidden & ~(layout.zeros | zeroBoundary);

    Workspace<Words> &workspace = getWorkspace<Words>();
    int (&center)[Words * 64] = workspace.build.center;
    int (&index)[Words * 64] = workspace.build.index;
    int count = 0;
    Mask anchored = 0;
    std::fill_n(index, cells, -1);
    (safe & ~layout.zeros).forEachSetBit([&](int cell) {
        if ((adjacent[cell] & hidden).popcount() < 2) return;
        index[cell] = count;
        center[count++] = cell;
    });
    if (count > capacity) return result;

    auto scope = [&](const ThrPCells<Words> &set) {
        Mask result = 0;
        set.forEachSetBit([&](int cell) { if (index[cell] >= 0) result |= Mask{1} << index[cell]; });
        return result;
    };
    anchored = scope(root.revealed);
    int fixed = wrong.popcount();

    using Factor = typename Workspace<Words>::Build::Factor;
    Factor (&factors)[Words * 64] = workspace.build.factors;
    int factorCount = 0;
    independent.forEachSetBit([&](int cell) {
        Mask members = scope(adjacent[cell]);
        if (index[cell] >= 0) members |= Mask{1} << index[cell];
        if (members) factors[factorCount++] = {members, false};
        else ++fixed;
    });
    (layout.mines & ~root.flags).forEachSetBit([&](int cell) {
        const Mask members = scope(adjacent[cell]);
        if (members) factors[factorCount++] = {members, true};
    });

    Mask neighbors[capacity], introductions[capacity]{};
    for (int i = 0; i < count; ++i) neighbors[i] = scope(adjacent[center[i]]);
    typename Workspace<Words>::Build::Opening (&openings)[Words * 64] = workspace.build.openings;
    int firstOpening[capacity], openingCount = 0;
    std::fill_n(firstOpening, count, -1);
    auto addOpening = [&](Mask members) {
        const int at = std::countr_zero(members);
        openings[openingCount] = {members, firstOpening[at]};
        firstOpening[at] = openingCount++;
        introductions[at] |= members;
        for (Mask scan = members; scan; scan &= scan - 1) neighbors[std::countr_zero(scan)] |= members & ~(scan & (~scan + 1));
    };

    ThrPCells<Words> zeros = uncoveredZeros;
    while (zeros.any()) {
        const Mask members = scope(expand(connected(zeros)));
        if (members) addOpening(members);
        else ++fixed;
    }
    if (anchored) {
        addOpening(anchored);
        --fixed;
    }

    FlatHashTable<std::uint64_t, int> (&sparse)[capacity] = workspace.sparse;
    typename Workspace<Words>::Factors layers[capacity]{};
    Mask (&bits)[Words * 64] = workspace.build.bits;
    Mask used = 0;
    int denseSize = 0;
    for (int i = 0; i < count; ++i) {
        typename Workspace<Words>::Factors &layer = layers[i];
        const int width = std::bit_width(used);
        layer.dense = width <= 14 ? denseSize : -1;
        if (layer.dense >= 0) denseSize += 1 << width;
        else sparse[i].clear();

        const Mask here = Mask{1} << i;
        for (int f = 0; f < factorCount; ++f) {
            const Factor &factor = factors[f];
            if (std::countr_zero(factor.members) == i) {
                if (used == ~Mask{}) return result;
                bits[f] = Mask{1} << std::countr_one(used);
                used |= bits[f];
            }
        }
        for (int f = 0; f < factorCount; ++f) {
            const Factor &factor = factors[f];
            if (!(factor.members & here)) continue;
            const Mask bit = bits[f];
            layer.hits |= bit;
            if (factor.flag) layer.flags |= bit;
            if (std::bit_width(factor.members) - 1 == i) {
                if (!factor.flag) layer.close |= bit;
                used &= ~bit;
            }
        }
        layer.keep = used;
    }
    vector<std::uint16_t> &dense = workspace.dense;
    constexpr std::uint16_t uncomputed = std::numeric_limits<std::uint16_t>::max();
    dense.resize(denseSize);
    if (denseSize) std::fill_n(dense.data, denseSize, uncomputed);
    int lowerStates = 0;
    auto lower = [&](auto &self, int i, Mask hits) -> int {
        if (i == count) return 0;
        const typename Workspace<Words>::Factors &here = layers[i];
        if (here.dense >= 0) {
            const int saved = dense[here.dense + hits];
            if (saved != uncomputed) return saved;
        } else if (const int *saved = sparse[i].find(hits)) return *saved;
        if (++lowerStates > 300000) return 0;
        const Mask covered = hits | here.hits;
        const int pass = CountBits()(here.close & ~hits) + self(self, i + 1, hits & here.keep);
        const int take = 1 + CountBits()((here.flags & ~hits) | (here.close & ~covered)) + self(self, i + 1, covered & here.keep);
        const int value = std::min(pass, take);
        if (here.dense >= 0) dense[here.dense + hits] = value;
        else sparse[i].emplace(hits, value);
        return value;
    };
    lower(lower, 0, 0);
    if (lowerStates > 300000) return result;

    // 下界把所有未处理中心都选上，因此只保留最宽松的分量数。
    Mask (&label)[capacity][capacity] = workspace.label;
    Mask scheduled[capacity]{};
    for (int i = 0; i < count; ++i) {
        const Mask remaining = (Mask{1} << i) - 1;
        Mask unvisited = (count == capacity ? ~Mask{} : (Mask{1} << count) - 1) & ~remaining;
        while (unvisited) {
            const int start = std::countr_zero(unvisited);
            const Mask id = Mask{1} << start;
            Mask pending = id;
            unvisited &= ~id;
            do {
                Mask next = 0;
                for (Mask group = pending; group; group &= group - 1) {
                    const int cell = std::countr_zero(group);
                    label[i][cell] = id;
                    next |= neighbors[cell];
                }
                pending = next & unvisited;
                unvisited &= ~pending;
            } while (pending);
        }
        for (int j = i; j < count; ++j)
            for (Mask pending = introductions[j]; pending; pending &= pending - 1)
                scheduled[i] |= label[i][std::countr_zero(pending)];
    }

    struct Frontier {
        Mask contacts[capacity];
        int size;

        Frontier() : size(0) {}
        bool append(Mask mask) {
            if (size == capacity) return false;
            contacts[size++] = mask;
            return true;
        }
    };
    auto connectionBound = [&](int step, const Frontier &in) {
        Mask merged[capacity];
        int groups = 0;
        Mask used = 0;
        for (int i = 0; i < in.size; ++i) {
            Mask join = 0;
            for (Mask scan = in.contacts[i]; scan; scan &= scan - 1) join |= label[step][std::countr_zero(scan)];
            used |= join;
            for (int j = 0; j < groups; ) {
                if (!(merged[j] & join)) { ++j; continue; }
                join |= merged[j];
                merged[j] = merged[--groups];
            }
            merged[groups++] = join;
        }
        return groups + CountBits()(scheduled[step] & ~used);
    };

    vectorPool<Mask> &contacts = workspace.contacts;
    vector<vectorPool<Mask>::vector> &geometries = workspace.geometries;
    FlatHashTable<std::uint64_t, std::uint32_t> &byContacts = workspace.byContacts;
    FlatHashTable<std::uint64_t, typename Workspace<Words>::Geometry> (&transitions)[capacity] = workspace.transitions;
    contacts.data.size = geometries.size = 0;
    geometries.push_back({0, 0});
    byContacts.clear();
    for (int i = 0; i < count; ++i) transitions[i].clear();

    auto intern = [&](Frontier &frontier) {
        if (!frontier.size) return std::uint32_t{0};
        std::sort(frontier.contacts, frontier.contacts + frontier.size);
        std::uint64_t key = frontier.size;
        for (int i = 0; i < frontier.size; ++i) key = (key ^ frontier.contacts[i]) * 0x9e3779b185ebca87ULL;
        while (const std::uint32_t *id = byContacts.find(key)) {
            const vectorPool<Mask>::vector &old = geometries[*id];
            if (old.count == (std::size_t)frontier.size
                    && std::equal(frontier.contacts, frontier.contacts + frontier.size, contacts.data.data + old.offset)) return *id;
            key += 0xd1b54a32d192ed03ULL;
        }
        const std::uint32_t id = geometries.size;
        vectorPool<Mask>::vector part = contacts.push_back();
        for (int i = 0; i < frontier.size; ++i) contacts.push_back(part, frontier.contacts[i]);
        geometries.push_back(part);
        byContacts.emplace(key, id);
        return id;
    };

    auto advance = [&](int i, std::uint32_t id) -> const typename Workspace<Words>::Geometry * {
        if (const typename Workspace<Words>::Geometry *cached = transitions[i].find(id)) return cached;
        const Mask head = Mask{1} << i;
        Frontier in;
        const vectorPool<Mask>::vector part = geometries[id];
        if (part.count) std::copy_n(contacts.data.data + part.offset, part.count, in.contacts);
        in.size = part.count;
        typename Workspace<Words>::Geometry result{{0, 0}, {0, 0}, connectionBound(i, in)};
        for (int take = 0; take < 2; ++take) {
            Frontier next;
            Mask join = take ? neighbors[i] & ~(head - 1) & ~head : 0;
            auto transfer = [&](Mask frontier) {
                if (take && (frontier & head)) join |= frontier & ~head;
                else if (const Mask rest = frontier & ~head) return next.append(rest);
                else ++result.cost[take];
                return true;
            };
            for (int j = 0; j < in.size; ++j)
                if (!transfer(in.contacts[j])) return nullptr;
            for (int j = firstOpening[i]; j >= 0; j = openings[j].next)
                if (!transfer(openings[j].scope)) return nullptr;
            if (take) {
                if (!join) ++result.cost[take];
                else if (!next.append(join)) return nullptr;
            }
            result.next[take] = intern(next);
        }
        typename Workspace<Words>::Geometry &stored = transitions[i][id];
        stored = result;
        return &stored;
    };

    vector<typename Workspace<Words>::Choice> &choices = workspace.choices;
    FlatHashTable<typename Workspace<Words>::MemoKey, std::uint32_t, typename Workspace<Words>::MemoHash> (&nodes)[capacity] = workspace.nodes;
    FlatHashTable<typename Workspace<Words>::MemoKey, int, typename Workspace<Words>::MemoHash> (&failures)[capacity] = workspace.failures;
    std::uint32_t path = 0;
    auto buildThrough = [&](int maximum) {
        choices.resize(2);
        choices[0] = {{0, 0}, 0};
        choices[1] = {{0, 0}, 1};
        for (int i = 0; i < count; ++i) {
            nodes[i].clear();
            failures[i].clear();
        }
        int visits = 0;
        bool exhausted = false;
        auto countPlans = [&](auto &self, int i, int limit, Mask hits, std::uint32_t id) -> std::uint32_t {
            if (limit < 0 || exhausted) return 0;
            if (i == count) return 1;
            const int minimum = lower(lower, i, hits);
            if (minimum > limit) return 0;
            const typename Workspace<Words>::MemoKey base{hits, id, 0};
            if (const int *over = failures[i].find(base))
                if (*over >= limit) return 0;
            const typename Workspace<Words>::MemoKey key{hits, id, limit};
            if (const std::uint32_t *cached = nodes[i].find(key)) return *cached;
            if (++visits > 1000000) {
                exhausted = true;
                return 0;
            }
            const typename Workspace<Words>::Geometry *geometry = advance(i, id);
            if (!geometry) {
                // 多个零区可以接到同一中心，前沿放不下时交给 DOM 精确计算。
                exhausted = true;
                return 0;
            }
            if (minimum + geometry->startups > limit) {
                failures[i][base] = limit;
                return 0;
            }

            const typename Workspace<Words>::Factors &layer = layers[i];
            typename Workspace<Words>::Choice next{{0, 0}, 0};
            for (int take = 0; take < 2 && next.plans <= 10000; ++take) {
                const Mask covered = take ? hits | layer.hits : hits;
                int cost = take + CountBits()(layer.close & ~covered) + geometry->cost[take];
                if (take) cost += CountBits()(layer.flags & ~hits);
                next.next[take] = self(self, i + 1, limit - cost, covered & layer.keep, geometry->next[take]);
                next.plans += choices[next.next[take]].plans;
            }
            if (!next.plans) {
                failures[i][base] = limit;
                return 0;
            }
            next.plans = std::min(next.plans, 10001);
            const std::uint32_t node = choices.size;
            choices.push_back(next);
            nodes[i].emplace(key, node);
            return node;
        };

        path = countPlans(countPlans, 0, maximum - fixed, 0, 0);
        return !exhausted && choices[path].plans <= 10000;
    };
    auto visitPlans = [&](auto &visit) {
        auto collect = [&](auto &self, int i, std::uint32_t edge, Mask selected) -> void {
            if (!edge) return;
            if (i == count) {
                visit(selected);
                return;
            }
            self(self, i + 1, choices[edge].next[0], selected);
            self(self, i + 1, choices[edge].next[1], selected | (Mask{1} << i));
        };
        collect(collect, 0, path, 0);
    };
    auto append = [&](Plans &part, Mask selected, const ThrPCells<Words> &regionOpens, const ThrPCells<Words> &regionZeros) {
        ThrPCells<Words> chords;
        for (; selected; selected &= selected - 1) chords.set(center[std::countr_zero(selected)]);
        const ThrPCells<Words> touching = expand(chords);
        Plan plan{chords, touching & layout.mines, regionOpens & ~(chords | touching), components.push_back()};
        ThrPCells<Words> pending = regionZeros | chords;
        while (pending.any()) {
            const ThrPCells<Words> component = connected(pending);
            if (!(component & root.revealed).any()) components.push_back(plan.components, component);
        }
        plans.push_back(part, plan);
    };

    if (buildThrough(budget)) {
        Plans part = plans.push_back();
        auto addComplete = [&](Mask selected) { append(part, selected, independent, uncoveredZeros); };
        visitPlans(addComplete);
        if (part.count) pool.regions.push_back(result.regions, part);
        result.coverage = Coverage::Complete;
        return result;
    }
    if (budget <= optimum || !buildThrough(optimum) || !path) return result;

    vector<Mask> &rootChoices = workspace.rootChoices, &projected = workspace.projectedChoices;
    rootChoices.size = 0;
    Mask usedChords = 0;
    auto addChoice = [&](Mask selected) { rootChoices.push_back(selected); usedChords |= selected; };
    visitPlans(addChoice);

    // 独立区域分别达到最少余击，组合起来正好是全部根最优方案。
    // 双击相连、共用旗或覆盖同一个待开格时，必须放进同一区域。
    ThrPCells<Words> pending = uncoveredZeros, otherOpens = independent;
    for (Mask selected = usedChords; selected; selected &= selected - 1) pending.set(center[std::countr_zero(selected)]);
    const ThrPCells<Words> shared = independent | layout.mines;
    while (pending.any()) {
        ThrPCells<Words> region, frontier;
        frontier.set(pending.firstSetBit());
        do {
            pending &= ~frontier;
            region |= frontier;
            const ThrPCells<Words> touching = expand(frontier);
            frontier = (touching | expand(touching & shared)) & pending;
        } while (frontier.any());

        const ThrPCells<Words> regionOpens = otherOpens & (region | expand(region));
        otherOpens &= ~regionOpens;
        const ThrPCells<Words> regionZeros = region & uncoveredZeros;
        const Mask members = scope(region) & usedChords;
        projected.resize(rootChoices.size);
        for (std::size_t i = 0; i < rootChoices.size; ++i) projected[i] = rootChoices[i] & members;
        std::sort(projected.data, projected.data + projected.size);
        const Mask *last = std::unique(projected.data, projected.data + projected.size);
        Plans part = plans.push_back();
        for (const Mask *it = projected.data; it != last; ++it) append(part, *it, regionOpens, regionZeros);
        pool.regions.push_back(result.regions, part);
    }
    if (otherOpens.any() || !result.regions.count) {
        Plans part = plans.push_back();
        append(part, 0, otherOpens, {});
        pool.regions.push_back(result.regions, part);
    }
    result.coverage = Coverage::RootOptimum;
    return result;
}

template <int Words>
int ThrPClickPlans::minimum(const ThrPGeometry<Words> &geometry, const ThrPStrategyBoard<Words> &layout,
                             const ThrPView<Words> &view, const Result<Words> &plans, const Pool<Words> &pool, int budget) {
    using Plan = typename Pool<Words>::Plan;
    if (!plans.regions.count) return overBudget;
    const ThrPCells<Words> *adjacent = geometry.adjacent;
    const ThrPCells<Words> safe = ThrPCells<Words>(geometry.board.cells) & ~layout.mines;
    const ThrPCells<Words> hidden = safe & ~view.revealed;
    const ThrPCells<Words> active = activeChords(hidden, adjacent);
    const ThrPCells<Words> missing = layout.mines & ~view.flags;
    const int wrong = (view.flags & safe).popcount();
    int best = budget - wrong + 1;
    for (const Plan &plan : pool.plans.span(pool.regions.span(plans.regions)[0])) {
        const span<const ThrPCells<Words>> parts{pool.components.span(plan.components).begin(), (int)plan.components.count};
        best = std::min(best, measure(plan, parts, hidden, active, view.revealed, missing, adjacent).clicks);
    }
    return best + wrong <= budget ? best + wrong : overBudget;
}

template <int Words>
void ThrPClickPlans::estimate(const ThrPGeometry<Words> &geometry, const ThrPStrategyBoard<Words> &layout,
                              const ThrPView<Words> &view, const Result<Words> &plans, const Pool<Words> &pool,
                              int optimum, Estimate<Words> &result, bool reuseChordCosts) {
    using Plan = typename Pool<Words>::Plan;
    using Plans = typename Pool<Words>::Plans;
    const ThrPCells<Words> *adjacent = geometry.adjacent;
    const ThrPCells<Words> safe = ThrPCells<Words>(geometry.board.cells) & ~layout.mines;
    const ThrPCells<Words> hidden = safe & ~view.revealed;
    const ThrPCells<Words> active = activeChords(hidden, adjacent);
    const ThrPCells<Words> missing = layout.mines & ~view.flags;
    int minimum = (view.flags & safe).popcount();
    Workspace<Words> &workspace = getWorkspace<Words>();
    std::uint16_t (&scratch)[Words * 64] = workspace.chordScratch;
    result.opens = result.bestChords = {};
    if (!reuseChordCosts) result.chordMask = {};
    auto remember = [&](const ThrPCells<Words> &chords, int clicks) {
        if (reuseChordCosts) return;
        chords.forEachSetBit([&](int center) {
            if (!result.chordMask.test(center) || clicks < scratch[center]) scratch[center] = clicks;
        });
        result.chordMask |= chords;
    };
    if (plans.regions.count == 1) {
        for (const Plan &plan : pool.plans.span(pool.regions.span(plans.regions)[0])) {
            const span<const ThrPCells<Words>> parts{pool.components.span(plan.components).begin(), (int)plan.components.count};
            const Cost<Words> cost = measure(plan, parts, hidden, active, view.revealed, missing, adjacent);
            if (cost.clicks + minimum == optimum) {
                result.opens |= cost.opens;
                result.bestChords |= cost.chords;
            }
            remember(cost.chords, cost.clicks);
        }
    } else {
        ThrPCells<Words> opens, chords;
        for (Plans region : pool.regions.span(plans.regions)) {
            int least = 2 * geometry.board.cells + 1;
            const ThrPCells<Words> prior = result.chordMask;
            ThrPCells<Words> regionOpens, regionChords;
            for (const Plan &plan : pool.plans.span(region)) {
                const span<const ThrPCells<Words>> parts{pool.components.span(plan.components).begin(), (int)plan.components.count};
                const Cost<Words> cost = measure(plan, parts, hidden, active, view.revealed, missing, adjacent);
                if (cost.clicks < least) {
                    least = cost.clicks;
                    regionOpens = regionChords = {};
                }
                if (cost.clicks == least) {
                    regionOpens |= cost.opens;
                    regionChords |= cost.chords;
                }
                remember(cost.chords, cost.clicks);
            }
            // 各区的中心互不重叠，记录本区采用该双击比本区最优多用的点击数。
            if (!reuseChordCosts) (result.chordMask & ~prior).forEachSetBit([&](int center) { scratch[center] -= least; });
            minimum += least;
            opens |= regionOpens;
            chords |= regionChords;
        }
        if (minimum == optimum) {
            result.opens = opens;
            result.bestChords = chords;
        }
    }
    if (reuseChordCosts) return;
    int rank = 0;
    result.chordMask.forEachSetBit([&](int center) { result.chordCosts[rank++] = scratch[center] + minimum; });
}

template void ThrPClickPlans::Pool<2>::clear();
template ThrPClickPlans::Result<2> ThrPClickPlans::build<2>(const ThrPGeometry<2> &, const ThrPStrategyBoard<2> &,
                                                           const ThrPView<2> &, int, int, Pool<2> &);
template int ThrPClickPlans::minimum<2>(const ThrPGeometry<2> &, const ThrPStrategyBoard<2> &, const ThrPView<2> &,
                                        const Result<2> &, const Pool<2> &, int);
template void ThrPClickPlans::estimate<2>(const ThrPGeometry<2> &, const ThrPStrategyBoard<2> &, const ThrPView<2> &,
                                          const Result<2> &, const Pool<2> &, int, Estimate<2> &, bool);
template void ThrPClickPlans::Pool<4>::clear();
template ThrPClickPlans::Result<4> ThrPClickPlans::build<4>(const ThrPGeometry<4> &, const ThrPStrategyBoard<4> &,
                                                           const ThrPView<4> &, int, int, Pool<4> &);
template int ThrPClickPlans::minimum<4>(const ThrPGeometry<4> &, const ThrPStrategyBoard<4> &, const ThrPView<4> &,
                                        const Result<4> &, const Pool<4> &, int);
template void ThrPClickPlans::estimate<4>(const ThrPGeometry<4> &, const ThrPStrategyBoard<4> &, const ThrPView<4> &,
                                          const Result<4> &, const Pool<4> &, int, Estimate<4> &, bool);
template void ThrPClickPlans::Pool<8>::clear();
template ThrPClickPlans::Result<8> ThrPClickPlans::build<8>(const ThrPGeometry<8> &, const ThrPStrategyBoard<8> &,
                                                           const ThrPView<8> &, int, int, Pool<8> &);
template int ThrPClickPlans::minimum<8>(const ThrPGeometry<8> &, const ThrPStrategyBoard<8> &, const ThrPView<8> &,
                                        const Result<8> &, const Pool<8> &, int);
template void ThrPClickPlans::estimate<8>(const ThrPGeometry<8> &, const ThrPStrategyBoard<8> &, const ThrPView<8> &,
                                          const Result<8> &, const Pool<8> &, int, Estimate<8> &, bool);

} // 命名空间 mss
