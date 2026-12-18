#pragma once

#include "core/cancellation.h"

#include "algo/thrp_engine/base/ratio.h"
#include "core/datastructure/vector.h"
#include "core/datastructure/vector_pool.h"
#include "game/position.h"

namespace mss::thrp {

struct JointFilter {
    struct Result {
        struct Layout {
            vectorPool<probability::ObservedBoard::CellId>::vector mines; // 本结果中该盘全部雷位的切片。
            int threeBV;
            int clicks; // 精确最少总击数，含已用击数。
        };

        vector<Layout> layouts;
        vectorPool<probability::ObservedBoard::CellId> mines;
    };

    // 按当前点击前沿联合筛选，覆写全部最小总击数满足 ThrP 门槛的相容雷图。
    // jointMemoryBytes 限制筛选和输出的动态存储，含扩容峰值。超预算清空结果并返回 false，零达标返回 true。
    bool filter(Position::State &position, Position::Pool &positions, Ratio minThrP, unsigned long long jointMemoryBytes,
                Result &result);
    template <class KeepRunning>
    bool filter(Position::State &position, Position::Pool &positions, Ratio minThrP, unsigned long long jointMemoryBytes,
                Result &result, KeepRunning &&keepRunning) {
        if (!keepRunning()) return false;
        Cancellation task(keepRunning);
        const bool accepted = filter(position, positions, minThrP, jointMemoryBytes, result);
        return accepted && !task.cancelled();
    }

  private:
    struct Workspace;
    Workspace &getWorkspace();
    template <bool Cancellable, class Graph, class Placement>
    bool place(Cancellation *task, Graph &g, Placement &p, const probability::ObservedBoard::Result &board, const vector<int> &status,
               std::uint64_t &memoryLeft);
    template <class Graph, class Ordering>
    bool order(Graph &g, Ordering &o, const vector<int> &state, const Position::State &position, Ratio minThrP,
               std::uint64_t &memoryLeft);
    template <class Graph, class Ordering>
    bool schedule(Graph &g, Ordering &o, const vector<int> &state, const Position::State &position, std::uint64_t &memoryLeft);
    template <bool Cancellable, class Graph>
    bool build(Cancellation *task, Graph &g, vector<int> &state, Position::State &position, Position::Pool &positions,
               Ratio minThrP, std::uint64_t &memoryLeft);
    template <class Diagram, class Edge>
    bool choice(Diagram &diagram, int variable, Edge safe, Edge mine, Edge &result, std::uint64_t &memoryLeft);
    template <bool filtering, bool Cancellable, class Diagram, class Edge, class Weights>
    bool apply(Cancellation *task, Diagram &diagram, Edge a, Edge b, const Diagram &other, long long balance, Weights weights, Edge &answer,
               std::uint64_t &memoryLeft);
    template <class Graph, class Frontier>
    bool project(const Graph &g, bool clicks, Frontier &geometry, std::uint64_t &memoryLeft);
    template <class Frontier, class Cell, class Layer, class Transition>
    bool next(Frontier &geometry, unsigned state, Cell cell, const Layer &layer, Transition &result, std::uint64_t &memoryLeft);
    template <class Frontier, class Cell, class Layer, class Transition>
    bool compute(Frontier &geometry, unsigned id, Cell cell, const Layer &l, Transition &result, std::uint64_t &memoryLeft);
    template <class Graph>
    void carry(const Graph &g, unsigned long long *p, int at);
    template <class Step>
    int digit(const Step &s, const unsigned long long *p);
    template <bool Cancellable, class Graph, class Walk, class Frontier, class Diagram>
    bool measure(Cancellation *task, const Graph &g, Walk &walk, Frontier &geometry, Diagram &bv, std::uint64_t &memoryLeft);
    template <class Money, bool Cancellable, class Graph, class Diagram, class Links, class History>
    bool solve(Cancellation *task, const Graph &g, const Diagram &bv, Diagram &output, Links &links, History &storage, int spent, Ratio minThrP,
               std::uint64_t &memoryLeft);
    template <bool Cancellable, class Graph, class Diagram>
    bool collect(Cancellation *task, const Graph &g, const Diagram &bv, const Diagram &output, Result &result, std::uint64_t &memoryLeft);
    template <bool Cancellable, class Graph, class Walk, class Links>
    bool evaluate(Cancellation *task, const Graph &g, Walk &walk, Links &links, int spent, Ratio minThrP, Result &result, std::uint64_t &memoryLeft);
};

} // 命名空间 mss::thrp
