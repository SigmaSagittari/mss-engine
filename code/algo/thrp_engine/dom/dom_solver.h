#pragma once

#include <cstdint>

#include "algo/thrp_engine/base/move.h"
#include "algo/thrp_engine/base/ratio.h"
#include "algo/thrp_engine/base/topology.h"
#include "core/cancellation.h"
#include "core/datastructure/dynamic_bitset.h"
#include "core/datastructure/grid.h"
#include "core/datastructure/span.h"
#include "core/datastructure/vector.h"
#include "core/datastructure/vector_pool.h"
#include "game/position.h"

namespace mss::thrp {

struct Dom {
    // 返回完成整盘的最小总击数。budget 为含端点的总击数上限，-1 表示不限，超限返回 -1。
    int minimum(const Grid<char> &mines);
    int minimum(const Grid<char> &mines, int budget);
    // 空盘最小总击数的位图快速入口：若调用方已完成零区划分，可直接传入位图省去重复建图。
    // mines 为全部雷格，isolated 为不挨任何零区的孤立数字格，openings 连续存放每个非空八连通零区的零格位图。
    // 每张位图按行优先从低位起排，占 ceil(rows * cols / 64) 个字（忽略末字多余位）；三者须对应同一张雷图。
    // 仅在本次调用期间读取输入，budget 与返回值约定同 minimum(mines, budget)。
    int minimum(int rows, int cols, span<const std::uint64_t> mines, span<const std::uint64_t> isolated,
                span<const std::uint64_t> openings, int budget);
    // 雷图须与局面相容。总击数含 position.clicks()，双击沿用当前实旗和用旗记录。
    int minimum(const Grid<char> &mines, const Position::State &position);
    int minimum(const Grid<char> &mines, const Position::State &position, int budget);

    // 从空盘开始，按原盘格号覆写最优操作序列。返回值和预算同 minimum，超限清空 moves。
    int plan(const Grid<char> &mines, vector<Move> &moves);
    int plan(const Grid<char> &mines, int budget, vector<Move> &moves);

    // island 只标出已完全确定的孤岛内的未揭格，mines 标出其中的雷，两者均与盘面等大。
    // 外围已揭数字的未揭邻格全部在岛内时，自动纳入可用双击中心。
    // 覆写为从当前局面解完该岛的最少击数操作序列，格号沿用原盘。
    void plan(const Position::State &position, const DynamicBitset &island, const DynamicBitset &mines, vector<Move> &moves);

    // 已知整盘精确最优总击数时，只还原第一招。取消时返回空招。
    Move first(const Position::State &position, const DynamicBitset &mines, int minimum);

    enum class Status { Ok, MemoryLimit, Cancelled };

    struct BatchResult {
        int threeBV;
        int dom; // 从未揭、无旗、零击的空盘开始计算。
        bool qualified;
    };

    // 通过当前线程的取消上下文中断求解。门槛须有限且非负，内存上限计入扩容峰值。仅 Ok 时输出有效。
    // 每盘连续占 ceil(rows * cols / 64) 个字。格号按行排列，低位在前，末字空位为零。
    // 同批雷数须一致，输出长度须等于盘数。调用方提供的输入输出缓冲区不计入内存上限。
    // result[i] 对应第 i 盘，重复盘逐项写回。达标判定含等号。
    // 仅 qualified 为 true 时可读取精确 threeBV 和 dom。允许按门槛剪枝，传 Ratio(0, 1) 求全批精确值。
    Status filterBatch(int rows, int cols, span<const std::uint64_t> words, Ratio minThrP,
                       std::uint64_t jointMemoryBytes, span<BatchResult> result);

  private:
    enum class Trace { None, First, All };
    struct Workspace;
    Workspace &getWorkspace();

    template <class Graph>
    void buildGraph(Graph &graph, const Position::State *position);
    template <class Graph>
    void connect(Graph &graph);
    template <class Graph>
    int partition(Graph &graph, bool reduce);
    template <class Graph, class Component>
    int schedule(Graph &graph, const Component &part);
    template <Trace trace, class Graph, class Sequence, class Process>
    bool components(Graph &graph, Sequence &sequence, int budget, Ratio gate,
                    BatchResult &value, std::uint64_t &left, Process process);
    template <Trace trace, bool Cancellable, class Sequence, class Branch, class Search, class Record>
    bool runMasks(Cancellation *task, const Sequence &sequence, const Branch &branch, int end,
                  Search &search, Record record, std::uint64_t &left);
    template <bool Cancellable, class Sequence, class Search>
    bool runBatch(Cancellation *task, Sequence &sequence, Search &search, span<BatchResult> results, std::uint64_t &left);
    template <Trace trace, class Graph>
    int solve(Graph &graph, int budget, DynamicBitset &chosen);
    template <Trace trace, class Graph>
    Move replay(Graph &graph, DynamicBitset &chosen, const Position::State *position, vector<Move> *moves);
};

} // 命名空间 mss::thrp
