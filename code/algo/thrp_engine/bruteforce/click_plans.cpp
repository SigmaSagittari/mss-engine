#include "algo/thrp_engine/bruteforce/click_plans.h"

#include <algorithm>
#include <bit>
#include <limits>

#include "core/compiler.h"
#include "core/datastructure/flat_hashtable.h"
#include "core/datastructure/hash.h"
#include "core/datastructure/span.h"

namespace mss::thrp {

template <int Words> struct ClickPlans::Pool<Words>::Plan {
    Cells<Words> chords;
    Cells<Words> flags;
    Cells<Words> independent;
    vectorPool<Cells<Words>>::vector components;
};

template <int Words>
void ClickPlans::Pool<Words>::clear() {
    plans.data.size = components.data.size = regions.data.size = 0;
}

template <int Words> struct ClickPlans::Residual {
    const vector<Cells<Words>> &adjacent;
    const Cells<Words> &revealed;
    Cells<Words> hidden, active, missing;
    int wrongFlags;

    Residual(const Board::Geometry<Words> &geometry, const Cells<Words> &mines, const BoardState<Words> &boardState)
        : adjacent(geometry.adjacent()), revealed(boardState.revealed),
          hidden(Cells<Words>(geometry.board.cells) & ~(mines | boardState.revealed)),
          active(hidden), missing(mines & ~boardState.flags), wrongFlags((boardState.flags & ~mines).popcount()) {
        hidden.forEachSetBit([&](int cell) { active |= adjacent[cell]; });
    }

    struct Cost {
        int clicks;
        Cells<Words> opens, chords;
    };

    Cost measure(const typename ClickPlans::Pool<Words>::Plan &plan, const vectorPool<Cells<Words>> &components) const {
        Cost cost{(plan.independent & hidden).popcount(), plan.independent, plan.chords & active};
        for (const Cells<Words> &component : components.span(plan.components)) {
            if ((component & revealed).any()) continue;
            cost.opens |= component;
            ++cost.clicks;
        }
        Cells<Words> needed = plan.flags & missing;
        if (needed.any() && cost.chords != plan.chords) {
            needed = {};
            cost.chords.forEachSetBit([&](int center) { needed |= adjacent[center] & missing; });
        }
        cost.clicks += cost.chords.popcount() + needed.popcount();
        return cost;
    }
};

template <int Words> struct ClickPlans::Workspace {

    struct Factors {
        unsigned long long hits, flags, close, keep;
        int dense;
    };

    using Mask = unsigned long long;
    struct Geometry {
        int next[2];
        int cost[2];
        int startups;
    };
    struct MemoKey {
        Mask hits;
        int geometry;
        int limit;
        bool operator==(const MemoKey &) const = default;
    };
    struct MemoHash {
        unsigned long long operator()(const MemoKey &key) const {
            return splitmix64(key.hits ^ (key.geometry * 0x9e3779b97f4a7c15ULL) ^ (unsigned int)key.limit);
        }
    };
    struct Choice {
        int next[2];
        int plans;
    };

    struct Factor { Mask members; bool flag; };
    struct Opening { Mask scope; int next; };
    struct Layer {
        Factors factors;
        Mask neighbors, introduced, scheduled;
        Mask label[maxCenters];
        int firstOpening;
    };

    // 危险：仅初始化当前雷图及扫描使用的前缀。bits 首次引入相应因子时赋值。
    int center[Words * 64], index[Words * 64];
    Factor factors[Words * 64];
    Opening openings[Words * 64];
    Mask bits[Words * 64];
    Layer layers[maxCenters];

    // 危险：省去逐格清零，estimate 首次遇到对应中心时写入，仅读取本次 chordMask 置位的格。
    int chordScratch[Words * 64];
    struct Contacts {
        using Part = vectorPool<Mask>::vector;
        struct Entry { Part signature; int next; };

        vectorPool<Mask> masks;
        vector<Entry> entries;
        FlatHashTable<Mask, int> heads; // 同一哈希的签名链，空签名编号固定为 0。

        void clear() {
            masks.data.size = entries.size = 0;
            entries.push_back({{0, 0}, 0});
            heads.clear();
        }

        span<const Mask> operator[](int id) const {
            const Part part = entries[id].signature;
            return {part.count ? masks.data.data + part.offset : nullptr, (int)part.count};
        }

        int intern(span<Mask> signature) {
            if (!signature.size) return 0;
            std::sort(signature.begin(), signature.end());
            Mask hash = signature.size;
            for (Mask word : signature) hash = splitmix64(hash ^ word);
            int &head = heads[hash];
            for (int id = head; id; id = entries[id].next) {
                const span<const Mask> existing = (*this)[id];
                if (signature.size == existing.size && std::equal(signature.begin(), signature.end(), existing.begin())) return id;
            }
            const Part part{masks.data.size, (unsigned int)signature.size};
            masks.data.resize(part.offset + part.count);
            std::copy_n(signature.begin(), signature.size, masks.data.data + part.offset);
            const int id = entries.size;
            entries.push_back({part, head});
            return head = id;
        }
    } contacts;
    FlatHashTable<unsigned long long, Geometry> transitions[maxCenters];
    FlatHashTable<MemoKey, int, MemoHash> nodes[maxCenters];
    FlatHashTable<MemoKey, int, MemoHash> failures[maxCenters];
    vector<Choice> choices;
    vector<Mask> rootChoices, projectedChoices;
    vector<int> dense;
    FlatHashTable<unsigned long long, int> sparse[maxCenters];
};

template <int Words> MSS_NOINLINE ClickPlans::Workspace<Words> &ClickPlans::getWorkspace() {
    static thread_local Workspace<Words> workspace;
    return workspace;
}

// 根部点击方案的连通图、下界与决策树分别计算，导出时才写入方案池。
template <int Words> struct ClickPlans::Sweep {
    using W = Workspace<Words>;
    using Contacts = typename W::Contacts;
    using Mask = unsigned long long;
    using Factors = typename W::Factors;
    using Opening = typename W::Opening;
    using Geometry = typename W::Geometry;
    using Choice = typename W::Choice;
    using MemoKey = typename W::MemoKey;
    static constexpr int capacity = maxCenters;
    static constexpr int lowerLimit = 300000, visitLimit = 1000000, planLimit = 10000;
    static constexpr int uncomputed = -1;
    // 决策边 0 被排除，边 1 到达终点。
    enum { rejected = 0, terminal = 1 };

    int count, fixed;
    const typename W::Layer (&layers)[capacity];
    const Opening (&openings)[Words * 64];
    vector<int> &dense;
    FlatHashTable<unsigned long long, int> (&sparse)[capacity];
    Contacts &contacts;
    FlatHashTable<unsigned long long, Geometry> (&transitions)[capacity];
    vector<Choice> &tree;
    FlatHashTable<MemoKey, int, typename W::MemoHash> (&nodes)[capacity];
    FlatHashTable<MemoKey, int, typename W::MemoHash> (&failures)[capacity];
    int lowerVisits, visits;
    bool exhausted;

    int minimum(int i, Mask hits) {
        if (i == count) return 0;
        const Factors &here = layers[i].factors;
        if (here.dense >= 0) {
            const int saved = dense[here.dense + hits];
            if (saved != uncomputed) return saved;
        } else if (const int *saved = sparse[i].find(hits)) return *saved;
        if (++lowerVisits > lowerLimit) return 0;
        const Mask covered = hits | here.hits;
        const int pass = CountBits()(here.close & ~hits) + minimum(i + 1, hits & here.keep);
        const int take = 1 + CountBits()((here.flags & ~hits) | (here.close & ~covered)) + minimum(i + 1, covered & here.keep);
        const int value = std::min(pass, take);
        if (here.dense >= 0) dense[here.dense + hits] = value;
        else sparse[i].emplace(hits, value);
        return value;
    }

    int lowerBound(int step, span<const Mask> in) const {
        Mask merged[capacity];
        int groups = 0;
        Mask used = 0;
        for (int i = 0; i < in.size; ++i) {
            Mask join = 0;
            for (Mask scan = in[i]; scan; scan &= scan - 1) join |= layers[step].label[std::countr_zero(scan)];
            used |= join;
            for (int j = 0; j < groups; ) {
                if (!(merged[j] & join)) { ++j; continue; }
                join |= merged[j];
                merged[j] = merged[--groups];
            }
            merged[groups++] = join;
        }
        return groups + CountBits()(layers[step].scheduled & ~used);
    }

    bool advance(int i, int id, Geometry &result) {
        if (const Geometry *cached = transitions[i].find(id)) {
            result = *cached;
            return true;
        }
        const span<const Mask> before = contacts[id];
        const int lower = lowerBound(i, before);
        const Mask head = Mask{1} << i;
        struct Projection {
            Mask center, merged;
            // 危险：只写有效分量，额外留一槽以便追加后检查是否超限。
            Mask skipped[capacity + 1], selected[capacity + 1];
            int skip, take, closedSkip, closedTake;

            Projection(Mask center, Mask future) : center(center), merged(future), skip(0), take(0), closedSkip(0), closedTake(0) {}

            void add(Mask component) {
                const Mask rest = component & ~center;
                if (rest) skipped[skip++] = rest;
                else ++closedSkip;
                if (component & center) merged |= rest;
                else if (rest) selected[take++] = rest;
                else ++closedTake;
            }
        } projection(head, layers[i].neighbors & ~(head | (head - 1)));
        for (Mask component : before) projection.add(component);
        for (int j = layers[i].firstOpening; j >= 0; j = openings[j].next) {
            projection.add(openings[j].scope);
            if (projection.skip > capacity || projection.take > capacity) return false;
        }
        if (projection.merged) projection.selected[projection.take++] = projection.merged;
        else ++projection.closedTake;
        if (projection.take > capacity) return false;
        result = {{contacts.intern({projection.skipped, projection.skip}), contacts.intern({projection.selected, projection.take})},
                  {projection.closedSkip, projection.closedTake}, lower};
        transitions[i].emplace(id, result);
        return true;
    }

    bool decisionTree(int budget, int &path) {
        tree.resize(2);
        tree[rejected] = {{0, 0}, 0};
        tree[terminal] = {{0, 0}, 1};
        for (int i = 0; i < count; ++i) {
            nodes[i].clear();
            failures[i].clear();
        }
        visits = 0;
        exhausted = false;
        path = countPlans(0, budget - fixed, 0, 0);
        return !exhausted && tree[path].plans <= planLimit;
    }

    int countPlans(int i, int limit, Mask hits, int id) {
        if (limit < 0 || exhausted) return rejected;
        if (i == count) return terminal;
        const int minimum = this->minimum(i, hits);
        if (minimum > limit) return rejected;
        const MemoKey base{hits, id, 0};
        if (const int *over = failures[i].find(base))
            if (*over >= limit) return rejected;
        const MemoKey key{hits, id, limit};
        if (const int *cached = nodes[i].find(key)) return *cached;
        if (++visits > visitLimit) {
            exhausted = true;
            return rejected;
        }
        Geometry geometry;
        if (!advance(i, id, geometry)) {
            // 多个零区可以接到同一中心，前沿放不下时交给 DOM 精确计算。
            exhausted = true;
            return rejected;
        }
        if (minimum + geometry.startups > limit) {
            failures[i][base] = limit;
            return rejected;
        }

        const Factors &layer = layers[i].factors;
        Choice next{{0, 0}, 0};
        for (int take = 0; take < 2 && next.plans <= planLimit; ++take) {
            const Mask covered = take ? hits | layer.hits : hits;
            int cost = take + CountBits()(layer.close & ~covered) + geometry.cost[take];
            if (take) cost += CountBits()(layer.flags & ~hits);
            next.next[take] = countPlans(i + 1, limit - cost, covered & layer.keep, geometry.next[take]);
            next.plans += tree[next.next[take]].plans;
        }
        if (!next.plans) {
            failures[i][base] = limit;
            return rejected;
        }
        next.plans = std::min(next.plans, planLimit + 1);
        const int node = tree.size;
        tree.push_back(next);
        nodes[i].emplace(key, node);
        return node;
    }

    template <typename Visit> void visit(int i, int edge, Mask selected, const Visit &output) const {
        if (edge == rejected) return;
        if (i == count) {
            output(selected);
            return;
        }
        visit(i + 1, tree[edge].next[0], selected, output);
        visit(i + 1, tree[edge].next[1], selected | (Mask{1} << i), output);
    }

};

template <int Words>
ClickPlans::Result<Words> ClickPlans::build(const Board::Geometry<Words> &geometry,
        const Cells<Words> &mines, const BoardState<Words> &root, int optimum, int budget, Pool<Words> &pool) {
    using Plan = typename Pool<Words>::Plan;
    using Plans = typename Pool<Words>::Region;
    using Mask = unsigned long long;
    const int cells = geometry.board.cells;
    constexpr int capacity = maxCenters;
    const vector<Cells<Words>> &adjacent = geometry.adjacent();
    const Cells<Words> safe = Cells<Words>(cells) & ~mines;
    const Cells<Words> hidden = safe & ~root.revealed;
    const Cells<Words> wrong = safe & root.flags;
    const Cells<Words> zeros = safe & ~geometry.neighborsOf(mines);
    const Cells<Words> uncoveredZeros = zeros & hidden;
    vectorPool<Plan> &plans = pool.plans;
    vectorPool<Cells<Words>> &components = pool.components;
    Result<Words> result;
    result.mines = mines;
    result.coverage = Result<Words>::Coverage::Unavailable;
    result.regions = pool.regions.push_back();

    Workspace<Words> &workspace = getWorkspace<Words>();
    int (&center)[Words * 64] = workspace.center;
    int (&index)[Words * 64] = workspace.index;
    struct PlanBuilder {
        const Board::Geometry<Words> &geometry;
        const int (&index)[Words * 64], (&center)[Words * 64];
        const Cells<Words> &mines, &revealed;
        vectorPool<Plan> &plans;
        vectorPool<Cells<Words>> &components;

        Mask scope(const Cells<Words> &set) const {
            Mask result = 0;
            set.forEachSetBit([&](int cell) { if (index[cell] >= 0) result |= Mask{1} << index[cell]; });
            return result;
        }

        void append(Plans &part, Mask selected, const Cells<Words> &regionOpens, const Cells<Words> &regionZeros) const {
            Cells<Words> chords;
            for (; selected; selected &= selected - 1) chords.set(center[std::countr_zero(selected)]);
            const Cells<Words> touching = geometry.neighborsOf(chords);
            Plan plan{chords, touching & mines, regionOpens & ~(chords | touching), components.push_back()};
            Cells<Words> pending = regionZeros | chords;
            while (pending.any()) {
                const Cells<Words> component = geometry.takeComponent(pending).cells;
                if (!(component & revealed).any()) components.push_back(plan.components, component);
            }
            plans.push_back(part, plan);
        }

    } graph{geometry, index, center, mines, root.revealed, plans, components};

    const Cells<Words> zeroBoundary = geometry.neighborsOf(zeros);
    if ((wrong & (zeros | zeroBoundary)).any() || (geometry.neighborsOf(zeros & root.revealed) & hidden).any()) return result;
    const Cells<Words> independent = hidden & ~(zeros | zeroBoundary);

    int count = 0;
    std::fill_n(index, cells, -1);
    (safe & ~zeros).forEachSetBit([&](int cell) {
        if ((adjacent[cell] & hidden).popcount() < 2) return;
        index[cell] = count;
        center[count++] = cell;
    });
    if (count > capacity) return result;

    const Mask anchored = graph.scope(root.revealed);
    int fixed = wrong.popcount();

    using Factor = typename Workspace<Words>::Factor;
    Factor (&factors)[Words * 64] = workspace.factors;
    int factorCount = 0;
    independent.forEachSetBit([&](int cell) {
        Mask members = graph.scope(adjacent[cell]);
        if (index[cell] >= 0) members |= Mask{1} << index[cell];
        if (members) factors[factorCount++] = {members, false};
        else ++fixed;
    });
    (mines & ~root.flags).forEachSetBit([&](int cell) {
        const Mask members = graph.scope(adjacent[cell]);
        if (members) factors[factorCount++] = {members, true};
    });

    typename Workspace<Words>::Layer (&layers)[capacity] = workspace.layers;
    for (int i = 0; i < count; ++i) {
        layers[i].factors = {};
        layers[i].neighbors = graph.scope(adjacent[center[i]]);
        layers[i].introduced = layers[i].scheduled = 0;
        layers[i].firstOpening = -1;
    }
    typename Workspace<Words>::Opening (&openings)[Words * 64] = workspace.openings;
    int openingCount = 0;
    // 已付种子在未揭零区之后登记，保持同一中心接触它们的顺序。
    Cells<Words> pendingZeros = uncoveredZeros;
    while (pendingZeros.any() || anchored) {
        const bool free = !pendingZeros.any();
        Cells<Words> nearby;
        if (!free) nearby = geometry.takeComponent(pendingZeros).neighbors;
        const Mask members = free ? anchored : graph.scope(nearby);
        if (!members) { ++fixed; continue; }
        const int at = std::countr_zero(members);
        openings[openingCount] = {members, layers[at].firstOpening};
        layers[at].firstOpening = openingCount++;
        layers[at].introduced |= members;
        Mask remaining = members;
        for (; remaining; remaining &= remaining - 1)
            layers[std::countr_zero(remaining)].neighbors |= members & ~(remaining & (~remaining + 1));
        if (free) { --fixed; break; }
    }

    FlatHashTable<unsigned long long, int> (&sparse)[capacity] = workspace.sparse;
    Mask (&bits)[Words * 64] = workspace.bits;
    Mask used = 0;
    int denseSize = 0;
    for (int i = 0; i < count; ++i) {
        typename Workspace<Words>::Factors &layer = layers[i].factors;
        const int width = std::bit_width(used);
        layer.dense = width <= 14 ? denseSize : -1;
        if (layer.dense >= 0) denseSize += 1 << width;
        else sparse[i].clear();

        const Mask here = Mask{1} << i;
        Mask closing = 0;
        for (int f = 0; f < factorCount; ++f) {
            const Factor &factor = factors[f];
            if (!(factor.members & here)) continue;
            if (!(factor.members & (here - 1))) {
                if (used == ~Mask{}) return result;
                bits[f] = Mask{1} << std::countr_one(used);
                used |= bits[f];
            }
            const Mask bit = bits[f];
            layer.hits |= bit;
            if (factor.flag) layer.flags |= bit;
            if (factor.members <= (here | (here - 1))) {
                closing |= bit;
                if (!factor.flag) layer.close |= bit;
            }
        }
        layer.keep = used &= ~closing;
    }
    vector<int> &dense = workspace.dense;
    dense.resize(denseSize);
    if (denseSize) std::fill_n(dense.data, denseSize, Sweep<Words>::uncomputed);
    typename Workspace<Words>::Contacts &contacts = workspace.contacts;
    Sweep<Words> sweep{count, fixed, layers, openings, dense, sparse, contacts, workspace.transitions,
                      workspace.choices, workspace.nodes, workspace.failures, 0, 0, false};
    sweep.minimum(0, 0);
    if (sweep.lowerVisits > sweep.lowerLimit) return result;

    // 全选未处理中心得到最宽松的分量数。倒序加入中心，每个分量以最小中心编号代表。
    int parent[capacity];
    Mask pending = 0;
    for (int i = count - 1; i >= 0; --i) {
        parent[i] = i;
        const Mask from = (Mask{1} << i) - 1;
        for (Mask rest = layers[i].neighbors & ~from; rest; rest &= rest - 1) {
            int id = std::countr_zero(rest);
            while (parent[id] != id) id = parent[id];
            parent[id] = i;
        }
        pending |= layers[i].introduced;
        for (int at = i; at < count; ++at) {
            parent[at] = parent[parent[at]];
            layers[i].label[at] = Mask{1} << parent[at];
            if (pending & (Mask{1} << at)) layers[i].scheduled |= layers[i].label[at];
        }
    }

    contacts.clear();
    for (int i = 0; i < count; ++i) workspace.transitions[i].clear();
    int path;

    if (sweep.decisionTree(budget, path)) {
        Plans part = plans.push_back();
        sweep.visit(0, path, 0, [&](Mask selected) { graph.append(part, selected, independent, uncoveredZeros); });
        if (part.count) pool.regions.push_back(result.regions, part);
        result.coverage = Result<Words>::Coverage::Complete;
        return result;
    }
    if (budget <= optimum || !sweep.decisionTree(optimum, path) || !path) return result;

    vector<Mask> &rootChoices = workspace.rootChoices, &projected = workspace.projectedChoices;
    rootChoices.size = 0;
    Mask usedChords = 0;
    sweep.visit(0, path, 0, [&](Mask selected) {
        rootChoices.push_back(selected);
        usedChords |= selected;
    });

    // 独立区域分别达到最少余击，组合起来正好是全部根最优方案。
    // 双击相连、共用旗或覆盖同一个待开格时，必须放进同一区域。
    Cells<Words> remaining = uncoveredZeros, otherOpens = independent;
    for (Mask selected = usedChords; selected; selected &= selected - 1) remaining.set(center[std::countr_zero(selected)]);
    const Cells<Words> shared = independent | mines;
    while (remaining.any()) {
        Cells<Words> region, frontier;
        frontier.set(remaining.firstSetBit());
        do {
            remaining &= ~frontier;
            region |= frontier;
            const Cells<Words> touching = geometry.neighborsOf(frontier);
            frontier = (touching | geometry.neighborsOf(touching & shared)) & remaining;
        } while (frontier.any());

        const Cells<Words> regionOpens = otherOpens & (region | geometry.neighborsOf(region));
        otherOpens &= ~regionOpens;
        const Cells<Words> regionZeros = region & uncoveredZeros;
        const Mask members = graph.scope(region) & usedChords;
        projected.resize(rootChoices.size);
        for (int i = 0; i < (int)rootChoices.size; ++i) projected[i] = rootChoices[i] & members;
        std::sort(projected.data, projected.data + projected.size);
        const int unique = std::unique(projected.data, projected.data + projected.size) - projected.data;
        Plans part = plans.push_back();
        for (int i = 0; i < unique; ++i) graph.append(part, projected[i], regionOpens, regionZeros);
        pool.regions.push_back(result.regions, part);
    }
    if (otherOpens.any() || !result.regions.count) {
        Plans part = plans.push_back();
        graph.append(part, 0, otherOpens, {});
        pool.regions.push_back(result.regions, part);
    }
    result.coverage = Result<Words>::Coverage::RootOptimum;
    return result;
}

template <int Words>
ClickPlans::Minimum ClickPlans::minimum(const Board::Geometry<Words> &geometry,
        const BoardState<Words> &boardState, const Result<Words> &plans, const Pool<Words> &pool, int budget) {
    if (!plans.regions.count) return {false, 0};
    const Residual<Words> residual(geometry, plans.mines, boardState);
    int best = budget - residual.wrongFlags + 1;
    for (const typename Pool<Words>::Plan &plan : pool.plans.span(pool.regions.span(plans.regions)[0]))
        best = std::min(best, residual.measure(plan, pool.components).clicks);
    const int clicks = best + residual.wrongFlags;
    if (clicks > budget) return {false, 0};
    return {true, clicks};
}

template <int Words>
void ClickPlans::estimate(const Board::Geometry<Words> &geometry,
        const BoardState<Words> &boardState, const Result<Words> &plans, const Pool<Words> &pool, int remaining, Estimate<Words> &result) {
    result.coverage = plans.coverage;
    scanEstimate<true>(geometry, boardState, plans, pool, remaining, result);
}

template <int Words>
void ClickPlans::refreshFirstMoves(const Board::Geometry<Words> &geometry,
        const BoardState<Words> &boardState, const Result<Words> &plans, const Pool<Words> &pool, int remaining, Estimate<Words> &result) {
    scanEstimate<false>(geometry, boardState, plans, pool, remaining, result);
}

template <bool WithChordCosts, int Words>
void ClickPlans::scanEstimate(const Board::Geometry<Words> &geometry,
        const BoardState<Words> &boardState, const Result<Words> &plans, const Pool<Words> &pool, int remaining, Estimate<Words> &result) {
    const Residual<Words> residual(geometry, plans.mines, boardState);
    int *scratch;
    if constexpr (WithChordCosts) {
        scratch = getWorkspace<Words>().chordScratch;
        result.chordMask = {};
    }
    const bool independent = plans.regions.count != 1;
    int minimum = residual.wrongFlags;
    Cells<Words> opens, chords;
    for (const typename Pool<Words>::Region region : pool.regions.span(plans.regions)) {
        int least = independent ? 2 * geometry.board.cells + 1 : remaining - minimum;
        Cells<Words> prior;
        if constexpr (WithChordCosts) prior = result.chordMask;
        Cells<Words> regionOpens, regionChords;
        for (const typename Pool<Words>::Plan &plan : pool.plans.span(region)) {
            const typename Residual<Words>::Cost cost = residual.measure(plan, pool.components);
            if (independent && cost.clicks < least) {
                least = cost.clicks;
                regionOpens = regionChords = {};
            }
            if (cost.clicks == least) {
                regionOpens |= cost.opens;
                regionChords |= cost.chords;
            }
            if constexpr (WithChordCosts) {
                cost.chords.forEachSetBit([&](int center) {
                    if (!result.chordMask.test(center) || cost.clicks < scratch[center]) scratch[center] = cost.clicks;
                });
                result.chordMask |= cost.chords;
            }
        }
        if (independent) {
            // 各区的中心互不重叠，只保留本区采用该双击比本区最优多用的点击数。
            if constexpr (WithChordCosts) (result.chordMask & ~prior).forEachSetBit([&](int center) { scratch[center] -= least; });
            minimum += least;
        }
        opens |= regionOpens;
        chords |= regionChords;
    }
    const bool matches = !independent || minimum == remaining;
    result.opens = matches ? opens : Cells<Words>{};
    result.bestChords = matches ? chords : Cells<Words>{};
    if constexpr (WithChordCosts) {
        int rank = 0;
        result.chordMask.forEachSetBit([&](int center) { result.chordCosts[rank++] = scratch[center] + minimum; });
    }
}

template <int Words>
typename ClickPlans::Estimate<Words>::Bound ClickPlans::Estimate<Words>::chordBound(
        const SearchMoves::Step &move, int remaining, int rootMinimum) const {
    const int cell = move.cell;
    const bool open = move.openBeforeChord;
    // 无双击方案时以高于最大预算的界排除该中心。
    int cost = std::numeric_limits<unsigned short>::max();
    if (chordMask.test(cell)) {
        const int word = cell / 64;
        const unsigned long long before = (1ULL << (cell % 64)) - 1;
        int rank = CountBits()(chordMask.word(word) & before);
        for (int i = 0; i < Words && i < word; ++i) rank += CountBits()(chordMask.word(i));
        cost = chordCosts[rank];
    }
    const int clicks = std::max(remaining + (open && !opens.test(cell)), cost);
    if (coverage == Result<Words>::Coverage::Complete) return {clicks, !open};
    // 仅有根最优方案时，未证明能以该招起步只把下界抬高一击。
    return {std::min(clicks, rootMinimum + 1), !open && bestChords.test(cell)};
}

template void ClickPlans::Pool<2>::clear();
template ClickPlans::Result<2> ClickPlans::build<2>(const Board::Geometry<2> &, const Cells<2> &,
    const BoardState<2> &, int, int, Pool<2> &);
template ClickPlans::Minimum ClickPlans::minimum<2>(const Board::Geometry<2> &, const BoardState<2> &,
    const Result<2> &, const Pool<2> &, int);
template void ClickPlans::estimate<2>(const Board::Geometry<2> &, const BoardState<2> &,
    const Result<2> &, const Pool<2> &, int, Estimate<2> &);
template void ClickPlans::refreshFirstMoves<2>(const Board::Geometry<2> &, const BoardState<2> &,
    const Result<2> &, const Pool<2> &, int, Estimate<2> &);
template ClickPlans::Estimate<2>::Bound ClickPlans::Estimate<2>::chordBound(const SearchMoves::Step &, int, int) const;

template void ClickPlans::Pool<4>::clear();
template ClickPlans::Result<4> ClickPlans::build<4>(const Board::Geometry<4> &, const Cells<4> &,
    const BoardState<4> &, int, int, Pool<4> &);
template ClickPlans::Minimum ClickPlans::minimum<4>(const Board::Geometry<4> &, const BoardState<4> &,
    const Result<4> &, const Pool<4> &, int);
template void ClickPlans::estimate<4>(const Board::Geometry<4> &, const BoardState<4> &,
    const Result<4> &, const Pool<4> &, int, Estimate<4> &);
template void ClickPlans::refreshFirstMoves<4>(const Board::Geometry<4> &, const BoardState<4> &,
    const Result<4> &, const Pool<4> &, int, Estimate<4> &);
template ClickPlans::Estimate<4>::Bound ClickPlans::Estimate<4>::chordBound(const SearchMoves::Step &, int, int) const;

template void ClickPlans::Pool<8>::clear();
template ClickPlans::Result<8> ClickPlans::build<8>(const Board::Geometry<8> &, const Cells<8> &,
    const BoardState<8> &, int, int, Pool<8> &);
template ClickPlans::Minimum ClickPlans::minimum<8>(const Board::Geometry<8> &, const BoardState<8> &,
    const Result<8> &, const Pool<8> &, int);
template void ClickPlans::estimate<8>(const Board::Geometry<8> &, const BoardState<8> &,
    const Result<8> &, const Pool<8> &, int, Estimate<8> &);
template void ClickPlans::refreshFirstMoves<8>(const Board::Geometry<8> &, const BoardState<8> &,
    const Result<8> &, const Pool<8> &, int, Estimate<8> &);
template ClickPlans::Estimate<8>::Bound ClickPlans::Estimate<8>::chordBound(const SearchMoves::Step &, int, int) const;

} // 命名空间 mss::thrp
