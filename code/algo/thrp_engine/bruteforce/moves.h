#pragma once

#include "algo/thrp_engine/bruteforce/strategy_type.h"
#include "core/datastructure/span.h"
#include "core/datastructure/vector_pool.h"

namespace mss {

struct ThrPMoves {
    struct Group {
        ThrPCells revealed;
        vectorPool<int>::vector layouts; // 借用 Result::layouts，清空或截断该段后失效。
    };

    struct Result {
        vector<Group> groups;
        vectorPool<int> layouts;
        ThrPCells flags;
    };

    int clicks(const ThrPMove &move, const ThrPView &view);
    bool play(const ThrPMove &move, const ThrPView &view, const ThrPStrategyBoard &board, ThrPCells &revealed);
    // 按走完后揭开的格子及其数字分组，组内保持雷图输入顺序；返回零区展开前直接揭开的格数。
    int group(const ThrPMove &move, const ThrPView &view, const vector<ThrPStrategyBoard> &boards, span<const int> layouts, Result &result);
    void moves(const ThrPView &view, const vector<ThrPStrategyBoard> &boards, span<const int> layouts, bool root, vector<ThrPMove> &moves);

  private:
    struct Targets {
        ThrPCells flags;
        ThrPCells cells;
    };

    Targets targets(const ThrPMove &move, const ThrPView &view);
    void removeDominated(const ThrPView &view, const vector<ThrPStrategyBoard> &boards, span<const int> layouts, vector<ThrPMove> &moves);
    void postponeChords(const ThrPView &view, const vector<ThrPStrategyBoard> &boards, span<const int> layouts, vector<ThrPMove> &moves);
    struct Workspace;
    Workspace &getWorkspace();
};

} // 命名空间 mss
