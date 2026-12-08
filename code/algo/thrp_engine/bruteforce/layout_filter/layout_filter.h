#pragma once

#include "algo/probability_engine/basic/basic.h"
#include "algo/thrp_engine/board.h"
#include "core/datastructure/dynamic_bitset.h"
#include "core/datastructure/vector.h"

#include <functional>

namespace mss::thrp {

// 枚举合法雷图并按最少余击筛出可达到目标 ThrP 的雷图。
struct LayoutFilter {
    struct Config {
        int minThrPPercent; // 达标门槛，百分数；为零时保留全部合法摆法。
        unsigned long long jointMemoryBytes; // 联合筛选的内存字节上限；为零时逐盘筛选。
    };

    struct Progress {
        unsigned long long analyzed; // 已筛过的合法摆法数，联合筛选完成前为 0。
        unsigned long long eligible; // 已筛过的摆法中能够达到目标的数量。
        unsigned long long domCalls; // 逐盘筛选中进入精确 DOM 求解的次数。
        unsigned long long nodes; // 联合筛选处理中间状态的次数，回退到逐盘筛选时保留。
    };

    template <int Words> struct Layout {
        Cells<Words> mines; // 雷格按盘面行优先格号置位。
        int threeBV; // 空盘只用单开完成这张雷图的最少点击数。
        int remaining; // 从当前搜索根完成这张雷图的最少余击。
    };

    template <int Words> struct Result {
        vector<Layout<Words>> layouts; // 依约束枚举顺序保存的达标雷图，由结果持有。
        unsigned long long domCalls; // 本次精确 DOM 调用次数，口径同 Progress。
        unsigned long long nodes; // 本次联合筛选中间状态数，口径同 Progress。

        Result() : domCalls(0), nodes(0) {}
    };

    // board 与 basic 对应同一有解盘面。flags 用盘面格号记录玩家的实旗，允许错旗。
    // spent 是已付点击。覆写 result；按全盘安全格数也无法达到门槛时直接返回空结果。
    // 联合筛选完成前只报告节点数。内存、窗口或状态表示超限时，按固定顺序逐盘筛选。
    // 输入和回调借用至返回。同一线程的筛选回调中不得再次开始任何 Words 的筛选。
    template <int Words> void select(const probability::ObservedBoard::Result &board, const probability::Basic::Result &basic,
                                     const DynamicBitset &flags, int spent, const Config &config,
                                     Result<Words> &result, const std::function<void(const Progress &)> &progress = {});

  private:
    enum { unrevealedDigit = 9 }; // 已知雷、已知安全和待定的未揭格共用此标记。

    template <int Words> struct Constraints {
        struct Equation {
            Cells<Words> unknown; // 同一揭示数字周围仍待定的格子。
            unsigned char demand; // 这些待定格必须含有的雷数。
        };

        Cells<Words> fixedMines, unknown;
        int remainingMines; // unknown 中必须放置的雷数。
        vector<unsigned char> digits; // 按盘面格号保存观测数字或未揭标记。
        vector<int> cells; // 待定格，顺序决定逐盘枚举及联合结果排序。
        vector<Equation> equations;
    };

    template <int Words> Constraints<Words> buildConstraints(const Board::Geometry<Words> &geometry,
                                                               const probability::ObservedBoard::Result &board,
                                                               const probability::Basic::Result &basic, Cells<Words> &revealed);
    template <int Words> void orderLayouts(const Constraints<Words> &constraints, vector<Layout<Words>> &layouts);
    struct JointFilter;
    template <int Words> struct Workspace;
    template <int Words> Workspace<Words> &getWorkspace();
    template <int Words> struct Enumeration;
};

} // 命名空间 mss::thrp
