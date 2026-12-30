#include "algo/thrp_engine/move_proof/move_proof.h"

#include <algorithm>
#include <bit>

#include "algo/zini_engine/base/click_plans.h"
#include "algo/zini_engine/dom/dom_solver.h"
#include "core/assert.h"
#include "core/compiler.h"
#include "core/datastructure/bit_mask.h"

namespace mss::thrp {

struct MoveProof::Workspace {
    // 每个目标占一位，记录原策略可能为哪些目标付过同一次单开或双击。
    // 危险：只在需要抵消新旗时分配，首次访问由 recorded 置位并初始化。
    struct Payment {
        std::uint8_t opens, chords;
    };

    struct Graph {
        zini::Topology topology;
        zini::ClickPlans::Frontier frontier;
        DynamicBitset safe, mines, hidden, zeros, eligible, recorded;
        vector<Payment> payments;
    } graph;
    DynamicBitset island, visited;
    vector<int> queue;
    vector<zini::Move> moves;
};

MSS_NOINLINE MoveProof::Workspace &MoveProof::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

template <class Graph>
bool MoveProof::prepare(Graph &graph, const Position::State &position, const Position::ProbabilityResult &probability,
                        const probability::Probability::Pool &probabilities) {
    zini::Topology &topology = graph.topology;
    zini::ClickPlans::Frontier &frontier = graph.frontier;
    DynamicBitset &safe = graph.safe;
    DynamicBitset &mines = graph.mines;
    DynamicBitset &hidden = graph.hidden;
    DynamicBitset &zeros = graph.zeros;

    const probability::ObservedBoard::Result &board = position.board;
    topology.reset(board.cells.rows(), board.cells.cols());
    const int cells = topology.cellCount();
    safe.resize(cells);
    safe.clear();
    mines.resize(cells);
    mines.clear();
    position.basic.safeCells([&](int cell) { safe.set(cell); });
    // Basic 的未揭 S、F，加上概率投影里的 H、T，恰好覆盖全部未揭格。
    hidden = safe;
    probability.boxes.frontierCells(probabilities, position.structure, [&](int cell, long double mine) {
        hidden.set(cell);
        if (mine == 0.0L) safe.set(cell);
        if (mine == 1.0L) mines.set(cell);
    });
    if (position.basic.unknownSum) {
        const long double t = probability.boxes.tCellProbability;
        if (t != 0.0L && !safe.any()) return false;
        position.basic.tCells([&](int cell) {
            hidden.set(cell);
            if (t == 0.0L) safe.set(cell);
            if (t == 1.0L) mines.set(cell);
        });
    } else if (!safe.any())
        return false;

    const probability::Basic::Mark *marks = position.basic.marks[0];
    for (int cell = 0, left = position.basic.mineSum; left && cell < cells; ++cell)
        if (marks[cell] == probability::Basic::Mark::F) {
            mines.set(cell);
            --left;
        }
    hidden.andNot(mines);
    frontier.hidden = hidden;
    frontier.hidden |= mines;
    // 只有自身及邻格都不可能为零的必安格才能单独证明一击。
    // 双击也必须至少含一个这样的目标，只收集它们邻接的已揭中心。
    zeros = hidden;
    mines.forEachSetBit([&](int mine) {
        for (int n : topology.adjacent(mine))
            zeros.reset(n);
    });
    return prepareLocal(graph);
}

bool MoveProof::localCheck(const Position::State &position, const DynamicBitset &hidden, const DynamicBitset &mines,
                           const DynamicBitset &safe, const DynamicBitset &zeros, zini::Move &move) {
    Workspace &workspace = getWorkspace();
    Workspace::Graph &graph = workspace.graph;
    graph.topology.reset(position.board.cells.rows(), position.board.cells.cols());
    graph.mines = mines;
    graph.safe = safe;
    graph.zeros = zeros;
    graph.frontier.hidden = hidden;
    graph.hidden = graph.frontier.hidden;
    graph.hidden.andNot(mines);
    return prepareLocal(graph) && localCheck(graph, position, move);
}

template <class Graph>
bool MoveProof::prepareLocal(Graph &graph) {
    zini::Topology &topology = graph.topology;
    zini::ClickPlans::Frontier &frontier = graph.frontier;
    DynamicBitset &eligible = graph.eligible, &safe = graph.safe, &zeros = graph.zeros;
    int cells = topology.cellCount();
    frontier.centers.resize(cells);
    frontier.centers.clear();
    eligible.resize(cells);
    eligible.clear();
    safe.forEachSetBit([&](int cell) {
        if (zeros.test(cell)) return;
        const span<const int> near = topology.adjacent(cell);
        for (int n : near)
            if (zeros.test(n)) return;
        eligible.set(cell);
        for (int n : near)
            frontier.centers.set(n);
    });
    frontier.centers.andNot(frontier.hidden);
    return true;
}

// 检查双击时，hidden 临时移除了这次双击的直接目标，只剩可能在目标外揭开的格。
template <class Graph>
bool MoveProof::hasOutside(Graph &graph, int center) {
    zini::Topology &topology = graph.topology;
    DynamicBitset &hidden = graph.hidden;
    for (int n : topology.adjacent(center))
        if (hidden.test(n)) return true;
    return false;
}

// 两个目标若可能由同一次双击揭开，原策略还须支付一面可抵扣的旗。
// 除本次新增的旗外，能被目标外的操作复用的旗不能抵扣。
template <class Graph>
bool MoveProof::pays(Graph &graph, int center, int added, const DynamicBitset &used) {
    zini::Topology &topology = graph.topology;
    DynamicBitset &mines = graph.mines;
    for (int mine : topology.adjacent(center)) {
        if (mine == added) return true;
        if (!mines.test(mine) || used.test(mine)) continue;
        bool shared = false;
        for (int other : topology.adjacent(mine))
            if (!mines.test(other) && hasOutside(graph, other)) {
                shared = true;
                break;
            }
        if (!shared) return true;
    }
    return false;
}

template <class Graph>
bool MoveProof::witness(Graph &graph, int target, int added, const DynamicBitset &used, unsigned bit, unsigned &prior) {
    zini::Topology &topology = graph.topology;
    zini::ClickPlans::Frontier &frontier = graph.frontier;
    DynamicBitset &mines = graph.mines;
    DynamicBitset &hidden = graph.hidden;
    DynamicBitset &zeros = graph.zeros;
    vector<Workspace::Payment> &payments = graph.payments;
    unsigned separate = prior;
    auto record = [&](int cell, bool chord) {
        if (added < 0) return;
        Workspace::Payment &payment = payments[cell];
        if (!graph.recorded.test(cell)) {
            graph.recorded.set(cell);
            payment = {};
        }
        std::uint8_t &seen = chord ? payment.chords : payment.opens;
        if ((seen & separate) && (!chord || !pays(graph, cell, added, used))) separate &= ~seen;
        seen |= (std::uint8_t)bit;
    };
    record(target, false);
    for (int c : topology.adjacent(target)) {
        if (mines.test(c)) continue;
        record(c, true);
        if (!hasOutside(graph, c)) continue;
        // c 同时揭开目标外的格时，要保留这次双击，改为省掉揭开 c 的一击。
        // c 自身必须是目标，且其原来的揭开方式不能再承担额外的外部覆盖。
        if (!frontier.hidden.test(c) || hidden.test(c)) return false;
        record(c, false);
        const span<const int> near = topology.adjacent(c);
        for (int other : near) {
            if (mines.test(other)) continue;
            const span<const int> covered = topology.adjacent(other);
            bool covers = true;
            for (int n : near)
                if (hidden.test(n) && n != other && std::find(covered.begin(), covered.end(), n) == covered.end()) {
                    covers = false;
                    break;
                }
            if (covers) continue;
            if (zeros.test(other) || hasOutside(graph, other)) return false;
            record(other, true);
        }
    }
    prior |= bit;
    return added < 0 || separate != 0;
}

template <class Graph>
bool MoveProof::chord(Graph &graph, int center, const Position::State &position, zini::Move &move) {
    zini::Topology &topology = graph.topology;
    zini::ClickPlans::Frontier &frontier = graph.frontier;
    DynamicBitset &mines = graph.mines;
    DynamicBitset &hidden = graph.hidden;
    DynamicBitset &zeros = graph.zeros;
    DynamicBitset &eligible = graph.eligible;
    vector<Workspace::Payment> &payments = graph.payments;
    // 插拔实旗免费，只有第一次用于双击的雷位计击。
    const int digit = probability::ObservedBoard().numberValue(position.board.cells[0][center]);
    if (!digit) return false;
    const span<const int> near = topology.adjacent(center);
    int added = -1;
    unsigned flags = 0, targets = 0, witnesses = 0;
    for (int i = 0; i < near.size; ++i) {
        const int n = near[i];
        if (mines.test(n)) {
            flags |= 1u << i;
            if (position.usedFlags.test(n)) continue;
            if (added >= 0) return false;
            added = n;
        } else if (hidden.test(n)) {
            if (zeros.test(n)) return false;
            targets |= 1u << i;
            if (eligible.test(n)) witnesses |= 1u << i;
        }
    }
    if (CountBits()(flags) != digit || CountBits()(witnesses) < 1 + (added >= 0)) return false;
    if (added >= 0) {
        payments.resize(topology.cellCount());
        graph.recorded.resize(topology.cellCount());
        graph.recorded.clear();
    }

    for (unsigned bits = targets; bits; bits &= bits - 1)
        hidden.reset(near[std::countr_zero(bits)]);
    unsigned prior = 0;
    for (unsigned bits = witnesses; bits; bits &= bits - 1) {
        const int i = std::countr_zero(bits);
        if (!witness(graph, near[i], added, position.usedFlags, 1u << i, prior)) continue;
        move = zini::ClickPlans().chord(topology, frontier, position.flags, center, (std::uint8_t)flags).move;
        return true;
    }
    for (unsigned bits = targets; bits; bits &= bits - 1)
        hidden.set(near[std::countr_zero(bits)]);
    return false;
}

template <class Graph>
bool MoveProof::single(Graph &graph, int cell) {
    zini::Topology &topology = graph.topology;
    DynamicBitset &mines = graph.mines;
    DynamicBitset &hidden = graph.hidden;
    for (int center : topology.adjacent(cell)) {
        if (mines.test(center)) continue;
        for (int n : topology.adjacent(center))
            if (n != cell && hidden.test(n)) return false;
    }
    return true;
}

template <class Graph>
bool MoveProof::localCheck(Graph &graph, const Position::State &position, zini::Move &move) {
    zini::ClickPlans::Frontier &frontier = graph.frontier;
    DynamicBitset &eligible = graph.eligible;
    if (firstMatch(frontier.centers, [&](int c) { return chord(graph, c, position, move); })) return true;
    return firstMatch(eligible, [&](int cell) {
        if (!single(graph, cell)) return false;
        move = zini::ClickPlans().open(cell).move;
        return true;
    });
}

// 只从未揭必安格扩展，已揭中心连接相邻的未揭块，必雷只记入边界。
template <class Graph>
bool MoveProof::closed(Graph &graph, int start, const Position::State &position, DynamicBitset &island, DynamicBitset &visited,
                       vector<int> &queue) {
    const zini::Topology &topology = graph.topology;
    const DynamicBitset &hidden = graph.frontier.hidden, &mines = graph.mines;
    island.clear();
    queue.clear();
    auto visit = [&](int c) {
        if (island.test(c)) return true;
        island.set(c);
        if (mines.test(c)) return true;
        if (visited.test(c) || (hidden.test(c) && (!graph.safe.test(c) || position.flags.test(c)))) return false;
        visited.set(c);
        queue.push_back(c);
        return true;
    };
    if (!visit(start)) return false;
    for (int i = 0; i < queue.size; ++i) {
        int c = queue[i];
        for (int n : topology.adjacent(c))
            if ((hidden.test(c) || hidden.test(n)) && !visit(n)) return false;
    }
    island &= hidden;
    // 能省击的中心至少有两个目标。新旗若也能服务岛外双击，岛内费用就不能独立结算。
    for (int i = 0; i < queue.size; ++i) {
        int center = queue[i], targets = 0;
        for (int n : topology.adjacent(center)) targets += island.test(n) && !mines.test(n);
        if (targets < 2) continue;
        if (position.board.cells[0][center] == probability::ObservedBoard::CellState::Num0) return false;
        for (int mine : topology.adjacent(center)) {
            if (!mines.test(mine) || position.usedFlags.test(mine)) continue;
            for (int other : topology.adjacent(mine)) {
                if (mines.test(other)) continue;
                for (int n : topology.adjacent(other))
                    if (graph.hidden.test(n) && !island.test(n)) return false;
            }
        }
    }
    return true;
}

template <class Graph>
bool MoveProof::isolatedIsland(Graph &graph, const Position::State &position, zini::Move &move) {
    Workspace &workspace = getWorkspace();
    DynamicBitset &island = workspace.island, &visited = workspace.visited;
    vector<int> &queue = workspace.queue;
    vector<zini::Move> &moves = workspace.moves;
    visited.resize(graph.topology.cellCount());
    visited.clear();
    island.resize(visited.size());
    if (!firstMatch(graph.safe, [&](int c) { return !visited.test(c) && closed(graph, c, position, island, visited, queue); }))
        return false;
    graph.mines &= island;
    zini::Dom().plan(position, island, graph.mines, moves);
    if (!Cancellation::Check().running()) return false;
    assert_(moves.size > 0, "含必安格的确定孤岛必须有解");
    move = moves[0];
    moves.clear();
    return true;
}

// 按格号升序检查，首个证明成立即停止。
template <class Test>
bool MoveProof::firstMatch(const DynamicBitset &cells, Test test) {
    for (int w = 0; w < cells.wordCount(); ++w)
        for (unsigned long long bits = cells.word(w); bits; bits &= bits - 1)
            if (test(w * 64 + std::countr_zero(bits))) return true;
    return false;
}

bool MoveProof::analyze(const Position::State &position, const Position::ProbabilityResult &probability,
                        const probability::Probability::Pool &probabilities, Result &result) {
    Workspace &workspace = getWorkspace();
    Workspace::Graph &graph = workspace.graph;
    if (!prepare(graph, position, probability, probabilities)) return false;
    zini::Move move;
    if (localCheck(graph, position, move))
        result = {Result::Kind::LocalCheck, move};
    else if (isolatedIsland(graph, position, move))
        result = {Result::Kind::IsolatedIsland, move};
    else
        return false;
    return true;
}

} // 命名空间 mss::thrp
