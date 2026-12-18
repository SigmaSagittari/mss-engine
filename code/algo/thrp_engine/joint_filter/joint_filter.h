#pragma once

#include <cstdint>

#include "algo/thrp_engine/base/ratio.h"
#include "core/cancellation.h"
#include "core/datastructure/span.h"
#include "core/datastructure/vector.h"
#include "core/datastructure/vector_pool.h"
#include "game/position.h"

namespace mss::thrp {

struct JointFilter {
    enum class Status { Ok, MemoryLimit, Cancelled };

    struct Result {
        struct Layout {
            vectorPool<probability::ObservedBoard::CellId>::vector mines;
            int threeBV;
            int clicks; // 从当前局面完成整盘的最少总击数，含已用击数。
        };

        vector<Layout> layouts;
        vectorPool<probability::ObservedBoard::CellId> mines;
    };

    struct BatchResult {
        int threeBV;
        int dom; // 从未揭、无旗、零击的空盘开始计算。
        bool qualified;
    };

    // 两个入口均通过 Cancellation::Check 读取当前线程的取消上下文，取消时返回 Cancelled。
    // 两个入口均接受有限非负门槛，内存上限计入内部动态存储的扩容峰值。仅 Ok 时输出有效。
    // 枚举当前局面的全部达标雷图，零达标也返回 Ok。失败时清空 result。
    Status filter(Position::State &position, Position::Pool &positions, Ratio minThrP,
                  std::uint64_t jointMemoryBytes, Result &result);

    // 每盘连续占 ceil(rows * cols / 64) 个字。格号按行排列，低位在前，末字空位为零。
    // 同批雷数须一致，输出长度须等于盘数。调用方提供的输入输出缓冲区不计入内存上限。
    // result[i] 对应第 i 盘，重复盘逐项写回。达标判定含等号。
    // 仅 qualified 为 true 时可读取精确 threeBV 和 dom。允许按门槛剪枝，传 Ratio(0, 1) 求全批精确值。
    Status filterBatch(int rows, int cols, span<const std::uint64_t> words, Ratio minThrP,
                       std::uint64_t jointMemoryBytes, span<BatchResult> result);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    template <bool Cancellable, class Graph, class Placement>
    bool place(Cancellation *task, Graph &g, Placement &p, const probability::ObservedBoard::Result &board, const vector<int> &status,
               std::uint64_t &memoryLeft);
    template <class Graph, class Ordering>
    bool order(Graph &g, Ordering &o, const vector<int> &state, int mines, int minimum, Ratio minThrP,
               std::uint64_t &memoryLeft);
    template <class Graph, class Ordering>
    bool schedule(Graph &g, Ordering &o, const vector<int> &state, const DynamicBitset *paid, std::uint64_t &memoryLeft);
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
    template <bool Cancellable, class Graph, class Diagram>
    bool evaluate(Cancellation *task, const Graph &g, int spent, Ratio minThrP, Diagram &bv, Diagram &output, std::uint64_t &memoryLeft);
    template <bool Cancellable, class Graph>
    bool buildBatch(Cancellation *task, Graph &g, span<const std::uint64_t> words, int stride, int mines,
                    Ratio threshold, std::uint64_t &left);
};

} // 命名空间 mss::thrp
