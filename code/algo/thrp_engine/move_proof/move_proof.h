#pragma once

#include "algo/zini_engine/base/move.h"
#include "game/position.h"

namespace mss::thrp {

struct MoveProof {
    struct Result {
        enum class Kind { LocalCheck, IsolatedIsland, UniqueCandidate };

        Kind kind;
        zini::Move move;
    };

    // 先做局部检查，再对孤岛调用 zini::Dom::plan，只取首招。成功时覆写 result，不跨步保留序列。
    // UniqueCandidate 由协调器在精确存活校验后发布。
    bool analyze(const Position::State &position, const Position::ProbabilityResult &probability,
                 const probability::Probability::Pool &probabilities, Result &result);

    bool localCheck(const Position::State &position, const DynamicBitset &hidden, const DynamicBitset &mines,
                    const DynamicBitset &safe, const DynamicBitset &zeros, zini::Move &move);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    template <class Graph>
    bool prepare(Graph &graph, const Position::State &position, const Position::ProbabilityResult &probability,
                 const probability::Probability::Pool &probabilities);
    template <class Graph>
    bool prepareLocal(Graph &graph);
    template <class Graph>
    bool hasOutside(Graph &graph, int center);
    template <class Graph>
    bool pays(Graph &graph, int center, int added, const DynamicBitset &used);
    template <class Graph>
    bool witness(Graph &graph, int target, int added, const DynamicBitset &used, unsigned bit, unsigned &prior);
    template <class Graph>
    bool chord(Graph &graph, int center, const Position::State &position, zini::Move &move);
    template <class Graph>
    bool single(Graph &graph, int cell);
    template <class Graph>
    bool localCheck(Graph &graph, const Position::State &position, zini::Move &move);
    template <class Graph>
    bool closed(Graph &graph, int start, const Position::State &position, DynamicBitset &island, DynamicBitset &visited,
                vector<int> &queue);
    template <class Graph>
    bool isolatedIsland(Graph &graph, const Position::State &position, zini::Move &move);
    template <class Test>
    bool firstMatch(const DynamicBitset &cells, Test test);
};

} // 命名空间 mss::thrp
