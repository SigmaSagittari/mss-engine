#include "algo/thrp_engine/bruteforce/click_plans.h"

#include <algorithm>
#include <bit>

#include "core/datastructure/flat_hashtable.h"

namespace mss {

struct ThrPClickPlans::Workspace {
    static constexpr int centers = 64;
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

    vectorPool<Mask> contacts;
    vector<vectorPool<Mask>::vector> geometries;
    FlatHashTable<std::uint64_t, std::uint32_t> byContacts;
    FlatHashTable<std::uint64_t, Geometry> transitions[centers];
    FlatHashTable<MemoKey, std::uint32_t, MemoHash> nodes[centers];
    FlatHashTable<MemoKey, int, MemoHash> failures[centers];
    vector<Choice> choices;
    vector<Mask> rootChoices, projectedChoices;
    vector<std::uint8_t> dense;
    FlatHashTable<std::uint64_t, int> sparse[centers];
};

__declspec(noinline) ThrPClickPlans::Workspace &ThrPClickPlans::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

void ThrPClickPlans::Pool::clear() {
    plans.data.size = components.data.size = regions.data.size = 0;
}

ThrPClickPlans::Result ThrPClickPlans::build(const ThrPStrategyBoard &layout, const ThrPView &root, int optimum, int budget, Pool &pool) {
    using Mask = std::uint64_t;
    constexpr int cells = ThrPBoard::cells;
    constexpr int capacity = Workspace::centers;
    const ThrPCells *adjacent = ThrPBoard().neighbors();
    const ThrPCells safe = ThrPCells(cells) & ~layout.mines;
    const ThrPCells hidden = safe & ~root.revealed;
    const ThrPCells wrong = safe & root.flags;
    const ThrPCells uncoveredZeros = layout.zeros & hidden;
    vectorPool<Plan> &plans = pool.plans;
    vectorPool<ThrPCells> &components = pool.components;
    Result result{Coverage::Unavailable, pool.regions.push_back()};

    auto expand = [&](const ThrPCells &set) {
        ThrPCells neighbors;
        set.forEachSetBit([&](int cell) { neighbors |= adjacent[cell]; });
        return neighbors;
    };
    auto connected = [&](ThrPCells &pending) {
        ThrPCells component, frontier;
        frontier.set(pending.firstSetBit());
        do {
            pending &= ~frontier;
            component |= frontier;
            frontier = expand(frontier) & pending;
        } while (frontier.any());
        return component;
    };

    const ThrPCells zeroBoundary = expand(layout.zeros);
    if ((wrong & (layout.zeros | zeroBoundary)).any() || (expand(layout.zeros & root.revealed) & hidden).any()) return result;
    const ThrPCells independent = hidden & ~(layout.zeros | zeroBoundary);

    int center[cells], index[cells], count = 0;
    Mask anchored = 0;
    std::fill_n(index, cells, -1);
    (safe & ~layout.zeros).forEachSetBit([&](int cell) {
        if ((adjacent[cell] & hidden).popcount() < 2) return;
        index[cell] = count;
        center[count++] = cell;
    });
    if (count > capacity) return result;

    auto scope = [&](const ThrPCells &set) {
        Mask result = 0;
        set.forEachSetBit([&](int cell) { if (index[cell] >= 0) result |= Mask{1} << index[cell]; });
        return result;
    };
    anchored = scope(root.revealed);
    int fixed = wrong.popcount();

    struct Factor {
        Mask members;
        bool flag;
    } factors[cells];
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
    struct Opening {
        Mask scope;
        int next;
    } openings[capacity];
    int firstOpening[capacity], openingCount = 0;
    std::fill_n(firstOpening, count, -1);
    auto addOpening = [&](Mask members) {
        const int at = std::countr_zero(members);
        openings[openingCount] = {members, firstOpening[at]};
        firstOpening[at] = openingCount++;
        introductions[at] |= members;
        for (Mask scan = members; scan; scan &= scan - 1) neighbors[std::countr_zero(scan)] |= members & ~(scan & (~scan + 1));
    };

    ThrPCells zeros = uncoveredZeros;
    while (zeros.any()) {
        const Mask members = scope(expand(connected(zeros)));
        if (members) addOpening(members);
        else ++fixed;
    }
    if (anchored) {
        addOpening(anchored);
        --fixed;
    }

    Workspace &workspace = getWorkspace();
    FlatHashTable<std::uint64_t, int> (&sparse)[capacity] = workspace.sparse;
    Workspace::Factors layers[capacity]{};
    Mask bits[cells], used = 0;
    int denseSize = 0;
    for (int i = 0; i < count; ++i) {
        Workspace::Factors &layer = layers[i];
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
    vector<std::uint8_t> &dense = workspace.dense;
    dense.resize(denseSize);
    if (denseSize) std::fill_n(dense.data, denseSize, 255);
    int lowerStates = 0;
    auto lower = [&](auto &self, int i, Mask hits) -> int {
        if (i == count) return 0;
        const Workspace::Factors &here = layers[i];
        if (here.dense >= 0) {
            const int saved = dense[here.dense + hits];
            if (saved != 255) return saved;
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
    Mask label[capacity][capacity], scheduled[capacity]{};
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
    FlatHashTable<std::uint64_t, Workspace::Geometry> (&transitions)[capacity] = workspace.transitions;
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

    auto advance = [&](int i, std::uint32_t id) {
        if (const Workspace::Geometry *cached = transitions[i].find(id)) return *cached;
        const Mask head = Mask{1} << i;
        Frontier in;
        const vectorPool<Mask>::vector part = geometries[id];
        if (part.count) std::copy_n(contacts.data.data + part.offset, part.count, in.contacts);
        in.size = part.count;
        Workspace::Geometry result{{0, 0}, {0, 0}, connectionBound(i, in)};
        for (int take = 0; take < 2; ++take) {
            Frontier next;
            Mask join = take ? neighbors[i] & ~(head - 1) & ~head : 0;
            auto transfer = [&](Mask frontier) {
                if (take && (frontier & head)) join |= frontier & ~head;
                else if (const Mask rest = frontier & ~head) next.contacts[next.size++] = rest;
                else ++result.cost[take];
            };
            for (int j = 0; j < in.size; ++j) transfer(in.contacts[j]);
            for (int j = firstOpening[i]; j >= 0; j = openings[j].next) transfer(openings[j].scope);
            if (take) {
                if (join) next.contacts[next.size++] = join;
                else ++result.cost[take];
            }
            result.next[take] = intern(next);
        }
        transitions[i].emplace(id, result);
        return result;
    };

    vector<Workspace::Choice> &choices = workspace.choices;
    FlatHashTable<Workspace::MemoKey, std::uint32_t, Workspace::MemoHash> (&nodes)[capacity] = workspace.nodes;
    FlatHashTable<Workspace::MemoKey, int, Workspace::MemoHash> (&failures)[capacity] = workspace.failures;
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
            const Workspace::MemoKey base{hits, id, 0};
            if (const int *over = failures[i].find(base))
                if (*over >= limit) return 0;
            const Workspace::MemoKey key{hits, id, limit};
            if (const std::uint32_t *cached = nodes[i].find(key)) return *cached;
            if (++visits > 1000000) {
                exhausted = true;
                return 0;
            }
            const Workspace::Geometry geometry = advance(i, id);
            if (minimum + geometry.startups > limit) {
                failures[i][base] = limit;
                return 0;
            }

            const Workspace::Factors &layer = layers[i];
            Workspace::Choice next{{0, 0}, 0};
            for (int take = 0; take < 2 && next.plans <= 10000; ++take) {
                const Mask covered = take ? hits | layer.hits : hits;
                int cost = take + CountBits()(layer.close & ~covered) + geometry.cost[take];
                if (take) cost += CountBits()(layer.flags & ~hits);
                next.next[take] = self(self, i + 1, limit - cost, covered & layer.keep, geometry.next[take]);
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
    auto append = [&](Plans &part, Mask selected, const ThrPCells &regionOpens, const ThrPCells &regionZeros) {
        ThrPCells chords;
        for (; selected; selected &= selected - 1) chords.set(center[std::countr_zero(selected)]);
        const ThrPCells touching = expand(chords);
        Plan plan{chords, touching & layout.mines, regionOpens & ~(chords | touching), components.push_back()};
        ThrPCells pending = regionZeros | chords;
        while (pending.any()) {
            const ThrPCells component = connected(pending);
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
    ThrPCells pending = uncoveredZeros, otherOpens = independent;
    for (Mask selected = usedChords; selected; selected &= selected - 1) pending.set(center[std::countr_zero(selected)]);
    const ThrPCells shared = independent | layout.mines;
    while (pending.any()) {
        ThrPCells region, frontier;
        frontier.set(pending.firstSetBit());
        do {
            pending &= ~frontier;
            region |= frontier;
            const ThrPCells touching = expand(frontier);
            frontier = (touching | expand(touching & shared)) & pending;
        } while (frontier.any());

        const ThrPCells regionOpens = otherOpens & (region | expand(region));
        otherOpens &= ~regionOpens;
        const ThrPCells regionZeros = region & uncoveredZeros;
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

ThrPCells ThrPClickPlans::activeChords(const ThrPCells &hidden, const ThrPCells *adjacent) {
    ThrPCells active = hidden;
    hidden.forEachSetBit([&](int cell) { active |= adjacent[cell]; });
    return active;
}

ThrPClickPlans::Cost ThrPClickPlans::measure(const Plan &plan, span<const ThrPCells> components, const ThrPCells &hidden, const ThrPCells &active,
                                        const ThrPCells &revealed, const ThrPCells &missing, const ThrPCells *adjacent) {
    Cost result{(plan.independent & hidden).popcount(), plan.independent, plan.chords & active};
    for (const ThrPCells &component : components) {
        if ((component & revealed).any()) continue;
        result.opens |= component;
        ++result.clicks;
    }
    ThrPCells needed = plan.flags & missing;
    if (needed.any() && result.chords != plan.chords) {
        needed = {};
        result.chords.forEachSetBit([&](int center) { needed |= adjacent[center] & missing; });
    }
    result.clicks += result.chords.popcount() + needed.popcount();
    return result;
}

int ThrPClickPlans::minimum(const ThrPStrategyBoard &layout, const ThrPView &view, const Result &plans, const Pool &pool, int budget) {
    if (!plans.regions.count) return overBudget;
    const ThrPCells *adjacent = ThrPBoard().neighbors();
    const ThrPCells safe = ThrPCells(ThrPBoard::cells) & ~layout.mines;
    const ThrPCells hidden = safe & ~view.revealed;
    const ThrPCells active = activeChords(hidden, adjacent);
    const ThrPCells missing = layout.mines & ~view.flags;
    const int wrong = (view.flags & safe).popcount();
    int best = budget - wrong + 1;
    for (const Plan &plan : pool.plans.span(pool.regions.span(plans.regions)[0])) {
        const span<const ThrPCells> parts{pool.components.span(plan.components).begin(), (int)plan.components.count};
        best = std::min(best, measure(plan, parts, hidden, active, view.revealed, missing, adjacent).clicks);
    }
    return best + wrong <= budget ? best + wrong : overBudget;
}

void ThrPClickPlans::estimate(const ThrPStrategyBoard &layout, const ThrPView &view, const Result &plans, const Pool &pool,
                            int optimum, Estimate &result) {
    const ThrPCells *adjacent = ThrPBoard().neighbors();
    const ThrPCells safe = ThrPCells(ThrPBoard::cells) & ~layout.mines;
    const ThrPCells hidden = safe & ~view.revealed;
    const ThrPCells active = activeChords(hidden, adjacent);
    const ThrPCells missing = layout.mines & ~view.flags;
    const int wrong = (view.flags & safe).popcount();
    result.opens = result.bestChords = {};
    std::fill_n(result.chords, ThrPBoard::cells, 255);
    if (plans.regions.count == 1) {
        for (const Plan &plan : pool.plans.span(pool.regions.span(plans.regions)[0])) {
            const span<const ThrPCells> parts{pool.components.span(plan.components).begin(), (int)plan.components.count};
            const Cost cost = measure(plan, parts, hidden, active, view.revealed, missing, adjacent);
            const int clicks = cost.clicks + wrong;
            if (clicks == optimum) {
                result.opens |= cost.opens;
                result.bestChords |= cost.chords;
            }
            cost.chords.forEachSetBit([&](int center) { result.chords[center] = std::min<int>(result.chords[center], clicks); });
        }
        return;
    }

    int minimum = wrong;
    ThrPCells opens, chords, measured;
    for (Plans region : pool.regions.span(plans.regions)) {
        int least = 2 * ThrPBoard::cells + 1;
        ThrPCells regionOpens, regionChords, activeChords;
        for (const Plan &plan : pool.plans.span(region)) {
            const span<const ThrPCells> parts{pool.components.span(plan.components).begin(), (int)plan.components.count};
            const Cost cost = measure(plan, parts, hidden, active, view.revealed, missing, adjacent);
            if (cost.clicks < least) {
                least = cost.clicks;
                regionOpens = regionChords = {};
            }
            if (cost.clicks == least) {
                regionOpens |= cost.opens;
                regionChords |= cost.chords;
            }
            activeChords |= cost.chords;
            cost.chords.forEachSetBit([&](int center) { result.chords[center] = std::min<int>(result.chords[center], cost.clicks); });
        }
        activeChords.forEachSetBit([&](int center) { if (result.chords[center] != 255) result.chords[center] -= least; });
        minimum += least;
        opens |= regionOpens;
        chords |= regionChords;
        measured |= activeChords;
    }
    // 当前余击下界至多等于各区最少余击之和；相等时，每一区都必须取到自己的最少余击。
    if (minimum == optimum) {
        result.opens = opens;
        result.bestChords = chords;
    }
    measured.forEachSetBit([&](int center) { result.chords[center] = std::min<int>(255, minimum + result.chords[center]); });
}

} // 命名空间 mss
