#pragma once

#include "algo/thrp_engine/bruteforce/strategy_type.h"
#include "core/datastructure/span.h"
#include "core/datastructure/vector_pool.h"

namespace mss {

template <int Words> struct ThrPMoves {
    struct Group {
        ThrPCells<Words> revealed;
        vectorPool<int>::vector layouts; // 借用 Result::layouts，清空或截断该段后失效。
    };

    struct Result {
        vector<Group> groups;
        vectorPool<int> layouts;
        ThrPCells<Words> flags;
    };

    int clicks(const ThrPMove &move);
    bool play(const ThrPGeometry<Words> &geometry, const ThrPMove &move, const ThrPView<Words> &view, const ThrPStrategyBoard<Words> &board, ThrPView<Words> &next);
    // 按走完后揭开的格子及其数字分组，组内保持雷图输入顺序；返回零区展开前直接揭开的格数。
    int group(const ThrPGeometry<Words> &geometry, const ThrPMove &move, const ThrPView<Words> &view, const vector<ThrPStrategyBoard<Words>> &boards, span<const int> layouts, Result &result);
    void moves(const ThrPGeometry<Words> &geometry, const ThrPView<Words> &view, const vector<ThrPStrategyBoard<Words>> &boards, span<const int> layouts, bool root, vector<ThrPMove> &moves);

  private:
    struct Targets {
        ThrPCells<Words> flags;
        ThrPCells<Words> cells;
    };

    Targets targets(const ThrPGeometry<Words> &geometry, const ThrPMove &move, const ThrPView<Words> &view);
    void removeDominated(const ThrPGeometry<Words> &geometry, const ThrPView<Words> &view, const vector<ThrPStrategyBoard<Words>> &boards, span<const int> layouts, vector<ThrPMove> &moves);
    void postponeChords(const ThrPGeometry<Words> &geometry, const ThrPView<Words> &view, const vector<ThrPStrategyBoard<Words>> &boards, span<const int> layouts, vector<ThrPMove> &moves);
    struct Workspace;
    Workspace &getWorkspace();
};

} // 命名空间 mss
