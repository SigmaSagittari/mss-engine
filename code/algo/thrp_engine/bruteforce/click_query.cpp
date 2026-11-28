#include "algo/thrp_engine/bruteforce/click_query.h"

#include <algorithm>

#include "algo/thrp_engine/dom/dom.h"

namespace mss {

std::size_t ThrPClickQuery::Cache::Hash::operator()(const Key &key) const {
    std::uint64_t revealed = key.revealed.word(0) ^ (key.revealed.word(1) * 0x9e3779b97f4a7c15ULL);
    std::uint64_t flags = key.flags.word(0) ^ (key.flags.word(1) * 0xd1b54a32d192ed03ULL);
    if constexpr (ThrPCells::kWordCount == 4) {
        revealed ^= (key.revealed.word(2) * 0xbf58476d1ce4e5b9ULL) ^ (key.revealed.word(3) * 0x94d049bb133111ebULL);
        flags ^= (key.flags.word(2) * 0x94d049bb133111ebULL) ^ (key.flags.word(3) * 0xbf58476d1ce4e5b9ULL);
    }
    return splitmix64(revealed ^ splitmix64(flags ^ key.layout));
}

void ThrPClickQuery::Cache::clear(const vector<ThrPStrategyBoard> &boards, span<const ThrPCells> regions) {
    queried = 0;
    distances.clear();
    regionDistances.clear();
    regionIds.size = 0;
    estimateIndex.clear();
    estimates.size = 0;
    planPool.clear();
    plans.resize(boards.size);
    for (std::size_t i = 0; i < boards.size; ++i) plans[i] = {Coverage::Untried, {0, 0}};
    if (regions.size < 2) return;
    regionIds.resize(boards.size * regions.size);
    for (int region = 0; region < regions.size; ++region) {
        for (int id = 0; id < (int)boards.size; ++id) {
            const ThrPCells local = boards[id].mines & regions[region];
            int previous = 0;
            while (previous < id && (boards[previous].mines & regions[region]) != local) ++previous;
            const int index = id * regions.size + region;
            regionIds[index] = previous == id ? index : regionIds[previous * regions.size + region];
        }
    }
}

void ThrPClickQuery::estimate(Cache &cache, int id, const ThrPStrategyBoard &layout, const ThrPView &view, int remaining,
                             bool skipRootOptimum, Estimate &result) {
    const ThrPClickPlans::Result &entry = cache.plans[id];
    result.coverage = entry.regions.count && !(skipRootOptimum && entry.coverage == Coverage::RootOptimum) ? entry.coverage : Coverage::Unavailable;
    if (result.coverage == Coverage::Unavailable) return;
    const Cache::Key key{view.revealed, view.flags, id};
    const std::uint32_t *known = cache.estimateIndex.find(key);
    // 同一盘面在给定剩余点击数下能采用的单击、双击会变。
    if (known && cache.estimates[*known].remaining == remaining) {
        result.moves = cache.estimates[*known].moves;
        return;
    }
    ThrPClickPlans().estimate(layout, view, entry, cache.planPool, remaining, result.moves);
    if (known) cache.estimates[*known] = {result.moves, remaining};
    else if (cache.estimates.size < (1U << 18)) {
        cache.estimateIndex.emplace(key, cache.estimates.size);
        cache.estimates.push_back({result.moves, remaining});
    }
}

ThrPClickQuery::Bound ThrPClickQuery::bound(const Estimate &estimate, const ThrPMove &move, bool opensCenter, int remaining, int rootMinimum) {
    if (estimate.coverage == Coverage::Unavailable) return {remaining, false};
    const bool chord = move.kind == ThrPMove::Kind::Chord;
    const bool optimalOpen = opensCenter && estimate.moves.opens.test(move.cell);
    int clicks = remaining;
    if (opensCenter && !optimalOpen) ++clicks;
    if (chord) clicks = std::max(clicks, (int)estimate.moves.chords[move.cell]);
    if (estimate.coverage == Coverage::Complete) return {clicks, move.kind == ThrPMove::Kind::Open || (chord && !opensCenter)};
    // 已有方案按下界完成，且能以这一击开头，就已求出走完这一击的最少余击。
    const bool exact = move.kind == ThrPMove::Kind::Open ? optimalOpen
        : chord && !opensCenter && estimate.moves.bestChords.test(move.cell);
    return {std::min(clicks, rootMinimum + 1), exact};
}

int ThrPClickQuery::minimum(Cache &cache, int id, const ThrPStrategyBoard &layout, const Request &request, const Root &root) {
    ThrPClickPlans::Result &plans = cache.plans[id];
    const ThrPView &view = request.view;
    const int budget = request.budget;
    const Cache::Key key{view.revealed, view.flags, id};
    int *known = cache.distances.find(key);
    if (known) {
        if (*known >= 0) return *known <= budget ? *known : overBudget;
        if (budget <= -*known - 1) return overBudget;
    } else {
        if (cache.queried == request.limit) return limitReached;
        ++cache.queried;
        known = &cache.distances[key];
    }
    if (request.exact >= 0) {
        *known = request.exact;
        return request.exact <= budget ? request.exact : overBudget;
    }

    if (plans.coverage == Coverage::Untried)
        plans = ThrPClickPlans().build(layout, root.view, root.minimum, root.budget, cache.planPool);
    if (plans.coverage == Coverage::Complete) {
        const int distance = ThrPClickPlans().minimum(layout, view, plans, cache.planPool, budget);
        *known = distance == overBudget ? -budget - 1 : distance;
        return distance;
    }
    const int distance = root.regions.size > 1 ? regionMinimum(cache, id, layout.mines, view, root.regions)
        : ThrPDom().minimum(layout.mines, view, 2 * ThrPBoard::cells).clicks;
    *known = distance;
    return distance <= budget ? distance : overBudget;
}

int ThrPClickQuery::regionMinimum(Cache &cache, int id, const ThrPCells &mines, const ThrPView &view, span<const ThrPCells> regions) {
    constexpr int cells = ThrPBoard::cells;
    const ThrPCells safe = ThrPCells(cells) & ~mines;
    const ThrPCells covered = safe & ~view.revealed;
    int total = 0;
    for (int i = 0; i < regions.size; ++i) {
        const ThrPCells &region = regions[i];
        if (!(region & covered).any()) continue;
        const Cache::Key key{view.revealed & region, view.flags & region, cache.regionIds[id * regions.size + i]};
        if (const int *known = cache.regionDistances.find(key)) total += *known;
        else {
            // 区外安全格视为已开，区域内的可用动作和旗费保持原样。
            const ThrPView local{key.revealed | (safe & ~region), key.flags};
            const int clicks = ThrPDom().minimum(mines, local, 2 * cells).clicks;
            cache.regionDistances.emplace(key, clicks);
            total += clicks;
        }
    }
    return total;
}

} // 命名空间 mss
