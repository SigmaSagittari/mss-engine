#include "algo/thrp_engine/bruteforce/click_query.h"

#include <algorithm>
#include <cstring>

#include "algo/thrp_engine/dom/dom.h"

namespace mss {

template <int Words> std::size_t ThrPClickQuery::Cache<Words>::Hash::operator()(const Key &key) const {
    const U128 hash = key.view.hash();
    return splitmix64(hash.lo ^ splitmix64(hash.hi ^ key.layout));
}

template <int Words> void ThrPClickQuery::Cache<Words>::clear(const vector<ThrPStrategyBoard<Words>> &boards, span<const ThrPCells<Words>> regions) {
    queried = 0;
    distances.clear();
    regionDistances.clear();
    regionIds.size = 0;
    estimateIndex.clear();
    estimates.size = chordCosts.data.size = 0;
    planPool.clear();
    plans.resize(boards.size);
    for (std::size_t i = 0; i < boards.size; ++i) plans[i] = {ThrPClickPlans::Coverage::Untried, {0, 0}};
    if (regions.size < 2) return;
    regionIds.resize(boards.size * regions.size);
    for (int region = 0; region < regions.size; ++region) {
        for (int id = 0; id < (int)boards.size; ++id) {
            const ThrPCells<Words> local = boards[id].mines & regions[region];
            int previous = 0;
            while (previous < id && (boards[previous].mines & regions[region]) != local) ++previous;
            const int index = id * regions.size + region;
            regionIds[index] = previous == id ? index : regionIds[previous * regions.size + region];
        }
    }
}

template <int Words> void ThrPClickQuery::estimate(const ThrPGeometry<Words> &geometry, Cache<Words> &cache, int id, const ThrPStrategyBoard<Words> &layout, const ThrPView<Words> &view, int remaining,
                             bool skipRootOptimum, Estimate<Words> &result) {
    const ThrPClickPlans::Result<Words> &entry = cache.plans[id];
    result.coverage = entry.regions.count && !(skipRootOptimum && entry.coverage == ThrPClickPlans::Coverage::RootOptimum) ? entry.coverage : ThrPClickPlans::Coverage::Unavailable;
    if (result.coverage == ThrPClickPlans::Coverage::Unavailable) return;
    const typename Cache<Words>::Key key{view, id};
    const std::uint32_t *known = cache.estimateIndex.find(key);
    typename Cache<Words>::CachedEstimate *cached = known ? &cache.estimates[*known] : nullptr;
    vectorPool<std::uint16_t> &chordCosts = cache.chordCosts;
    if (cached) {
        result.moves.chordMask = cached->chordMask;
        const vectorPool<std::uint16_t>::vector part = cached->chordCosts;
        if (part.count)
            std::memcpy(result.moves.chordCosts, chordCosts.data.data + part.offset, part.count * sizeof(std::uint16_t));
        if (cached->remaining == remaining) {
            result.moves.opens = cached->opens;
            result.moves.bestChords = cached->bestChords;
            return;
        }
    }

    ThrPClickPlans().estimate(geometry, layout, view, entry, cache.planPool, remaining, result.moves, cached != nullptr);
    if (cached) {
        // 余击下界只影响最优动作，当前局面的双击代价切片继续复用。
        cached->opens = result.moves.opens;
        cached->bestChords = result.moves.bestChords;
        cached->remaining = remaining;
        return;
    }

    // 按实际分配的容量计入索引、记录和代价池，扩容接口也计入尚未释放的旧缓冲。
    constexpr std::uint64_t estimateBudget = 96ULL * 1024 * 1024;
    std::uint64_t memoryLeft = estimateBudget - cache.estimateIndex.allocatedBytes()
        - cache.estimates.allocatedBytes() - chordCosts.data.allocatedBytes();
    const std::size_t index = cache.estimates.size;
    const std::size_t count = result.moves.chordMask.popcount();
    const vectorPool<std::uint16_t>::vector part{chordCosts.data.size, count};
    if (!cache.estimates.push_back({result.moves.opens, result.moves.bestChords, result.moves.chordMask, part, remaining}, memoryLeft)) return;
    if (!chordCosts.data.resize(part.offset + part.count, memoryLeft) || !cache.estimateIndex.emplace(key, index, memoryLeft)) {
        cache.estimates.size = index;
        chordCosts.pop_back(part);
        return;
    }
    if (part.count)
        std::memcpy(chordCosts.data.data + part.offset, result.moves.chordCosts, part.count * sizeof(std::uint16_t));
}

template <int Words> ThrPClickQuery::Bound ThrPClickQuery::bound(const Estimate<Words> &estimate, const ThrPMove &move, int remaining, int rootMinimum) {
    if (estimate.coverage == ThrPClickPlans::Coverage::Unavailable) return {remaining, false};
    int clicks = remaining;
    bool exact;
    if (move.kind == ThrPMove::Kind::Open) {
        exact = estimate.moves.opens.test(move.cell);
        clicks += !exact;
    } else if (move.kind == ThrPMove::Kind::Chord) {
        clicks = std::max<int>(clicks, estimate.moves.chordCost(move.cell));
        exact = estimate.moves.bestChords.test(move.cell);
    } else if (move.kind == ThrPMove::Kind::OpenAndChord) {
        clicks += !estimate.moves.opens.test(move.cell);
        clicks = std::max<int>(clicks, estimate.moves.chordCost(move.cell));
        exact = false;
    } else return {remaining, false};
    if (estimate.coverage == ThrPClickPlans::Coverage::Complete) return {clicks, move.kind != ThrPMove::Kind::OpenAndChord};
    // 已有方案按下界完成，且能以这一击开头，就已求出走完这一击的最少余击。
    return {std::min(clicks, rootMinimum + 1), exact};
}

template <int Words>
int ThrPClickQuery::regionMinimum(const ThrPGeometry<Words> &geometry, Cache<Words> &cache, int id, const ThrPCells<Words> &mines,
                                  const ThrPView<Words> &view, span<const ThrPCells<Words>> regions) {
    const int cells = geometry.board.cells;
    const ThrPCells<Words> safe = ThrPCells<Words>(cells) & ~mines;
    const ThrPCells<Words> covered = safe & ~view.revealed;
    int total = 0;
    for (int i = 0; i < regions.size; ++i) {
        const ThrPCells<Words> &region = regions[i];
        if (!(region & covered).any()) continue;
        const typename Cache<Words>::Key key{{view.revealed & region, view.flags & region}, cache.regionIds[id * regions.size + i]};
        if (const int *known = cache.regionDistances.find(key)) total += *known;
        else {
            // 区外安全格视为已开，区域内的可用动作和旗费保持原样。
            const ThrPView<Words> local{key.view.revealed | (safe & ~region), key.view.flags};
            const int clicks = ThrPDom().minimum(geometry, mines, local, 2 * cells).clicks;
            cache.regionDistances.emplace(key, clicks);
            total += clicks;
        }
    }
    return total;
}

template <int Words> int ThrPClickQuery::minimum(const ThrPGeometry<Words> &geometry, Cache<Words> &cache, int id, const ThrPStrategyBoard<Words> &layout, const Request<Words> &request, const Root<Words> &root) {
    ThrPClickPlans::Result<Words> &plans = cache.plans[id];
    const ThrPView<Words> &view = request.view;
    const int budget = request.budget;
    const typename Cache<Words>::Key key{view, id};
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

    if (plans.coverage == ThrPClickPlans::Coverage::Untried)
        plans = ThrPClickPlans().build(geometry, layout, root.view, root.minimum, root.budget, cache.planPool);
    if (plans.coverage == ThrPClickPlans::Coverage::Complete) {
        const int distance = ThrPClickPlans().minimum(geometry, layout, view, plans, cache.planPool, budget);
        *known = distance == overBudget ? -budget - 1 : distance;
        return distance;
    }
    const int distance = root.regions.size > 1 ? regionMinimum(geometry, cache, id, layout.mines, view, root.regions)
        : ThrPDom().minimum(geometry, layout.mines, view, 2 * geometry.board.cells).clicks;
    *known = distance;
    return distance <= budget ? distance : overBudget;
}

template void ThrPClickQuery::Cache<2>::clear(const vector<ThrPStrategyBoard<2>> &, span<const ThrPCells<2>>);
template int ThrPClickQuery::minimum<2>(const ThrPGeometry<2> &, Cache<2> &, int, const ThrPStrategyBoard<2> &, const Request<2> &, const Root<2> &);
template void ThrPClickQuery::estimate<2>(const ThrPGeometry<2> &, Cache<2> &, int, const ThrPStrategyBoard<2> &,
                                          const ThrPView<2> &, int, bool, Estimate<2> &);
template ThrPClickQuery::Bound ThrPClickQuery::bound<2>(const Estimate<2> &, const ThrPMove &, int, int);
template void ThrPClickQuery::Cache<4>::clear(const vector<ThrPStrategyBoard<4>> &, span<const ThrPCells<4>>);
template int ThrPClickQuery::minimum<4>(const ThrPGeometry<4> &, Cache<4> &, int, const ThrPStrategyBoard<4> &, const Request<4> &, const Root<4> &);
template void ThrPClickQuery::estimate<4>(const ThrPGeometry<4> &, Cache<4> &, int, const ThrPStrategyBoard<4> &,
                                          const ThrPView<4> &, int, bool, Estimate<4> &);
template ThrPClickQuery::Bound ThrPClickQuery::bound<4>(const Estimate<4> &, const ThrPMove &, int, int);
template void ThrPClickQuery::Cache<8>::clear(const vector<ThrPStrategyBoard<8>> &, span<const ThrPCells<8>>);
template int ThrPClickQuery::minimum<8>(const ThrPGeometry<8> &, Cache<8> &, int, const ThrPStrategyBoard<8> &, const Request<8> &, const Root<8> &);
template void ThrPClickQuery::estimate<8>(const ThrPGeometry<8> &, Cache<8> &, int, const ThrPStrategyBoard<8> &,
                                          const ThrPView<8> &, int, bool, Estimate<8> &);
template ThrPClickQuery::Bound ThrPClickQuery::bound<8>(const Estimate<8> &, const ThrPMove &, int, int);

} // 命名空间 mss
