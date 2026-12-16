#pragma once

#include "algo/thrp_engine/base/move.h"
#include "core/datastructure/dynamic_bitset.h"
#include "core/datastructure/grid.h"
#include "core/datastructure/vector.h"
#include "game/position.h"

namespace mss::thrp {

struct Dom {
    // 返回完成整盘的最小总击数。budget 为含端点的总击数上限，-1 表示不限，超限返回 -1。
    int minimum(const Grid<char> &mines);
    int minimum(const Grid<char> &mines, int budget);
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

  private:
    enum class Trace { None, First, All };
    struct Workspace;
    Workspace &getWorkspace();
    template <class Graph>
    void build(Graph &graph, const Grid<char> *layout, const Position::State *position, const DynamicBitset *island,
               const DynamicBitset *knownMines);
    template <class Graph>
    bool linked(Graph &graph, int a, int b);
    template <class Graph>
    bool redundant(Graph &graph, int c);
    template <class Graph>
    void prune(Graph &graph);
    template <class Graph>
    int find(Graph &graph, int cell);
    template <class Graph>
    void join(Graph &graph, int a, int b);
    template <class Graph>
    int partition(Graph &graph);
    template <class Graph, class Component>
    void lowerBound(Graph &graph, Component &part);
    template <class Graph>
    void intervals(Graph &graph, const int *start, int count);
    template <class Graph>
    void greedy(Graph &graph, int *start, int count, int window, bool reverse, vector<int> &score);
    template <class Graph, class Component, class Search>
    int schedule(Graph &graph, Search &search, const Component &part);
    template <bool Cancellable, class Stop, class Graph, class Component, class Search>
    int component(Stop *task, Graph &graph, Search &search, const Component &part, int limit, Trace trace);
    template <class Graph>
    int solve(Graph &graph, int budget, Trace trace);
    template <class Graph>
    void replay(Graph &graph, DynamicBitset &flags, vector<Move> &moves);
};

} // 命名空间 mss::thrp
