#include "algo/thrp_engine/move_proof/isolated_island.h"

#include <bit>

#include "core/compiler.h"

namespace mss::thrp {

template <int Words> struct IsolatedIsland::Workspace {
    struct Action {
        unsigned int opens, pivot;
        Cells<Words> flags;
        int cell;
    };

    // 危险：不可达的子集只初始化 cost，转移首次到达该子集时再写其余字段。
    struct Node {
        unsigned int opened;
        Cells<Words> flags;
        int cost, first;
    };

    vector<Action> actions;
    vector<Node> nodes;
};

template <int Words>
MSS_NOINLINE IsolatedIsland::Workspace<Words> &IsolatedIsland::getWorkspace() {
    static thread_local Workspace<Words> workspace;
    return workspace;
}

template <int Words>
Move IsolatedIsland::prove(const Board::Geometry<Words> &geometry, const BoardState<Words> &state,
        const Cells<Words> &mines, const Cells<Words> &safe) {
    const Cells<Words> hidden = Cells<Words>(geometry.board.cells) & ~(state.revealed | mines);
    const Cells<Words> uncertain = hidden & ~safe;
    Cells<Words> pending = hidden & safe;
    Move best;
    int saving = -1; // 尚未选中孤岛，允许首个岛的省击数为零。
    while (pending.any()) {
        Cells<Words> island, layer;
        layer.set(pending.firstSetBit());
        bool closed = true;
        do {
            island |= layer;
            pending &= ~layer;
            const Cells<Words> near = geometry.neighborsOf(layer);
            const Cells<Words> rings = near | geometry.neighborsOf(near);
            closed &= !(rings & uncertain).any();
            layer = rings & pending;
        } while (layer.any());

        // 影响本岛揭格的数字和双击中心只依赖两圈内的雷位。
        if (!closed || (island & state.flags).any()) continue;
        const Move move = solveIsland(geometry, state, mines, island, saving);
        if (move.kind != Move::Kind::None) best = move;
    }
    return best;
}

template <int Words>
Move IsolatedIsland::solveIsland(const Board::Geometry<Words> &geometry, const BoardState<Words> &state,
        const Cells<Words> &mines, const Cells<Words> &island, int &saving) {
    constexpr int maxIslandCells = 32, maxActions = 16;
    const int size = island.popcount();
    if (size > maxIslandCells || size - 1 <= saving) return {};

    using Action = typename Workspace<Words>::Action;
    using Node = typename Workspace<Words>::Node;
    Workspace<Words> &workspace = getWorkspace<Words>();
    vector<Action> &actions = workspace.actions;
    vector<Node> &nodes = workspace.nodes;
    actions.resize(0);

    const vector<Cells<Words>> &adjacent = geometry.adjacent();
    // 危险：只填岛内格的局部编号，以及 cells、opens 中对应的前 size 项。
    int ids[Cells<Words>::kBitCount], cells[maxIslandCells];
    unsigned int opens[maxIslandCells];
    Cells<Words> zeros;
    int next = 0;
    island.forEachSetBit([&](int cell) {
        ids[cell] = next;
        cells[next] = cell;
        opens[next] = 1U << next;
        ++next;
        if (!(adjacent[cell] & mines).any()) zeros.set(cell);
    });
    auto local = [&](const Cells<Words> &within) {
        unsigned int mask = 0;
        within.forEachSetBit([&](int cell) { mask |= 1U << ids[cell]; });
        return mask;
    };

    unsigned int singles = ~0U >> (maxIslandCells - size), zeroStarts = 0;
    while (zeros.any()) {
        const typename Board::Geometry<Words>::Component region = geometry.takeComponent(zeros);
        const int first = region.cells.firstSetBit();
        const unsigned int expanded = local(island & (region.cells | region.neighbors));
        region.cells.forEachSetBit([&](int cell) { opens[ids[cell]] = expanded; });
        zeroStarts |= 1U << ids[first];
        singles &= ~expanded;
        actions.push_back({expanded, 0, {}, first});
    }
    const int zeroActions = actions.size;
    Cells<Words> newFlags;
    bool zeroChord = false;
    const Cells<Words> centers = geometry.neighborsOf(island) & (state.revealed | island);
    centers.forEachSetBit([&](int center) {
        const Cells<Words> &near = adjacent[center];
        const Cells<Words> targets = near & island;
        if (targets.popcount() < 2) return;
        const Cells<Words> aroundMines = near & mines;
        if (!aroundMines.any()) {
            zeroChord |= state.revealed.test(center);
            return;
        }
        unsigned int covered = 0;
        targets.forEachSetBit([&](int cell) { covered |= opens[ids[cell]]; });
        const Cells<Words> added = aroundMines & ~state.flags;
        const unsigned int pivot = island.test(center) ? 1U << ids[center] : 0U;
        newFlags |= added;
        actions.push_back({covered | pivot, pivot, added, center});
    });
    if (zeroChord) return {}; // 已揭零格的双击也能省击时，当前动作集不足以证优。
    const Cells<Words> outside = Cells<Words>(geometry.board.cells) & ~(island | state.revealed | mines);
    if (newFlags.any() && (geometry.neighborsOf(newFlags) & geometry.neighborsOf(outside) & ~mines).any())
        return {}; // 本岛新付的旗费须与岛外分开。

    // 已揭双击中心可由覆盖更广且旗费更少的中心取代。同效保留格号小的中心。
    for (int i = zeroActions; i < (int)actions.size; ++i) {
        const Action &from = actions[i];
        if (from.pivot) continue;
        bool redundant = false;
        for (int j = zeroActions; j < (int)actions.size; ++j) {
            const Action &to = actions[j];
            if (j == i || to.pivot || (from.opens & ~to.opens) || (to.flags & ~from.flags).any()) continue;
            if (from.opens != to.opens || from.flags != to.flags || to.cell < from.cell) {
                redundant = true;
                break;
            }
        }
        if (!redundant) continue;
        actions[i--] = actions[actions.size - 1];
        --actions.size;
    }
    const int count = actions.size;
    if (count > maxActions) return {};

    const unsigned int limit = 1U << count;
    nodes.resize(limit);
    for (unsigned int i = 1; i < limit; ++i) nodes[i].cost = size + 1;
    nodes[0] = {0, {}, 0, 0};
    const unsigned int singleTargets = singles | zeroStarts;
    int best = std::popcount(singleTargets);
    int firstAction = -1; // 当前最优方案全靠单开时，没有选中的子集动作。
    // 同一子集的揭格和实旗相同，只保留到达它所需的最少点击。
    for (unsigned int mask = 0; mask < limit; ++mask) {
        const Node &node = nodes[mask];
        if (node.cost >= best) continue;
        for (unsigned int unused = (limit - 1) & ~mask; unused; unused &= unused - 1) {
            const int index = std::countr_zero(unused);
            const Action &action = actions[index];
            if (!(action.opens & ~action.pivot & ~node.opened)) continue;
            const int cost = node.cost + 1 + ((action.pivot & ~node.opened) != 0) + (action.flags & ~node.flags).popcount();
            Node &nextNode = nodes[mask | (1U << index)];
            if (cost >= nextNode.cost || cost >= best) continue;
            const int first = mask ? node.first : index;
            nextNode = {node.opened | action.opens, node.flags | action.flags, cost, first};
            const int total = cost + std::popcount(singleTargets & ~nextNode.opened);
            if (total >= best) continue;
            best = total;
            firstAction = first;
        }
    }
    if (size - best <= saving) return {};
    saving = size - best;
    if (firstAction < 0) return {Move::Kind::Open, cells[std::countr_zero(singleTargets)]};
    const Action &lead = actions[firstAction];
    if (firstAction < zeroActions || lead.pivot) return {Move::Kind::Open, lead.cell};
    return {Move::Kind::Chord, lead.cell, geometry.neighborFlags(lead.cell, lead.flags)};
}

template Move IsolatedIsland::prove<2>(const Board::Geometry<2> &, const BoardState<2> &, const Cells<2> &, const Cells<2> &);
template Move IsolatedIsland::prove<4>(const Board::Geometry<4> &, const BoardState<4> &, const Cells<4> &, const Cells<4> &);
template Move IsolatedIsland::prove<8>(const Board::Geometry<8> &, const BoardState<8> &, const Cells<8> &, const Cells<8> &);

} // 命名空间 mss::thrp
