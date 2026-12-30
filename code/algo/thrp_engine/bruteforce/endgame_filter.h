#pragma once

#include <cstdint>
#include "algo/zini_engine/base/ratio.h"
#include "core/cancellation.h"
#include "core/datastructure/vector_pool.h"
#include "game/position.h"

namespace mss::thrp {

struct EndgameFilter {
    enum class Status { Ok, MemoryLimit, Cancelled };

    struct Result {
        struct Layout {
            // 切片属于本次 Result::mines。清空结果或下次用它筛选时失效。
            vectorPool<probability::ObservedBoard::CellId>::vector mines;
            int threeBV;
            int clicks; // 从当前局面完成整盘的最少总击数，含已用击数。
        };

        vector<Layout> layouts;
        vectorPool<probability::ObservedBoard::CellId> mines;
    };

    // 通过当前线程的取消上下文中断求解。门槛须有限且非负，内存上限计入扩容峰值。
    // 枚举当前局面的全部达标雷图，零达标也返回 Ok。失败时清空 result。
    Status filter(Position::State &position, Position::Pool &positions, zini::Ratio minThrP,
                  std::uint64_t jointMemoryBytes, Result &result);

  private:
    struct Workspace;
    Workspace &getWorkspace();

    template <class Graph>
    bool order(Graph &graph, int mines, int minimum, zini::Ratio minThrP, std::uint64_t &left);
    template <bool Cancellable, class Graph>
    bool build(Cancellation *task, Position::State &position, Position::Pool &positions,
               zini::Ratio minThrP, Graph &graph, std::uint64_t &left);
    template <class Graph, class Window, class Zeros>
    bool project(const Graph &graph, Window &window, Zeros &zeros, std::uint64_t &left);
    template <class Window, class Cell, class Layer>
    bool transition(Window &window, unsigned state, Cell cell, const Layer &layer, std::uint64_t &left);
    template <bool Cancellable, class Graph, class Diagram, class Plan>
    bool prepare(Cancellation *task, const Graph &graph, Diagram &bv, Plan &plan, std::uint64_t &left);
    template <bool filtering, bool Cancellable, class Diagram, class Edge>
    bool apply(Cancellation *task, Diagram &output, const Diagram &other, Edge &answer, Edge b,
               long long balance, typename Diagram::Weights weights, std::uint64_t &left);
    template <bool Cancellable, class Plan, class Diagram>
    bool solve(Cancellation *task, Plan &plan, const Diagram &bv, Diagram &output, int spent, zini::Ratio minThrP, std::uint64_t &left);
    template <bool Cancellable, class Graph, class Diagram>
    bool collect(Cancellation *task, Graph &graph, const Diagram &bv, const Diagram &output, Result &result, std::uint64_t &left);
};

} // 命名空间 mss::thrp
