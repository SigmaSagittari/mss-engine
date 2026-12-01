#pragma once

#include "algo/thrp_engine/bruteforce/strategy_type.h"
#include "core/datastructure/span.h"
#include "core/datastructure/vector_pool.h"

namespace mss {

// 生成策略搜索的招法，并在单张或一组雷图上推演同一招。
struct ThrPMoves {
    template <int Words> struct Group {
        ThrPCells<Words> revealed;
        vectorPool<int>::vector layouts; // 来自 Result::layouts，覆写结果或截断该段后失效。
    };

    template <int Words> struct Result {
        vector<Group<Words>> groups;
        vectorPool<int> layouts;
        ThrPCells<Words> flags;
    };

    // move 是可执行的非空招法，返回单开、双击及插拔旗合计的点击数。
    int clicks(const ThrPMove &move);
    // move 和 view 使用 geometry 的格号，board 对应同一局面。踩雷或邻旗不符时返回 false，否则填入 next。
    template <int Words> bool play(const ThrPGeometry<Words> &geometry, const ThrPMove &move, const ThrPView<Words> &view,
                                   const ThrPStrategyBoard<Words> &board, ThrPView<Words> &next);
    // layouts 是 boards 中同一观测局面的雷图下标，输入仅借用至返回。
    // 将成功结果按揭格和数字分组，组内保留输入顺序。返回直接揭格数，不含零区展开；全败时返回零。
    template <int Words> int group(const ThrPGeometry<Words> &geometry, const ThrPMove &move, const ThrPView<Words> &view,
                                   const vector<ThrPStrategyBoard<Words>> &boards, span<const int> layouts, Result<Words> &result);
    // layouts 非空，按 boards 中同一观测局面的雷图下标读取。覆写 moves；root 为真时只生成可直接执行的首招。
    template <int Words> void moves(const ThrPGeometry<Words> &geometry, const ThrPView<Words> &view,
                                    const vector<ThrPStrategyBoard<Words>> &boards, span<const int> layouts, bool root, vector<ThrPMove> &moves);

  private:
    template <int Words> struct Targets;
    template <int Words> struct Workspace;
    template <int Words> Workspace<Words> &getWorkspace();
    template <int Words> Targets<Words> targets(const ThrPGeometry<Words> &geometry, const ThrPMove &move, const ThrPView<Words> &view);
    template <int Words> void removeDominated(const ThrPGeometry<Words> &geometry, const ThrPView<Words> &view,
                                              const vector<ThrPStrategyBoard<Words>> &boards, span<const int> layouts, vector<ThrPMove> &moves);
    template <int Words> void postponeChords(const ThrPGeometry<Words> &geometry, const ThrPView<Words> &view,
                                             const vector<ThrPStrategyBoard<Words>> &boards, span<const int> layouts, vector<ThrPMove> &moves);
};

} // 命名空间 mss
