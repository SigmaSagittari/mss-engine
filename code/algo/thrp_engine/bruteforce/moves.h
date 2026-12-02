#pragma once

#include <bit>

#include "algo/thrp_engine/thrp_type.h"
#include "core/datastructure/span.h"
#include "core/datastructure/vector_pool.h"

namespace mss::thrp {

// 生成策略搜索的招法，并在单张或一组雷图上推演同一招。
struct Moves {
    enum class Stage {
        Root, // 网页可执行的独立单开、拔旗和双击。
        Continuation // 可合并单开与双击，并在观测可区分雷图时推迟双击。
    };

    template <int Words> struct Result {
        struct Group {
            Cells<Words> revealed; // 执行该招后的全部已揭格，含原先已揭及零区展开。
            vectorPool<int>::vector layouts; // 来自 Result::layouts，覆写结果或截断该段后失效。
        };

        vector<Group> groups; // 成功执行该招的观测分组。
        vectorPool<int> layouts; // 各组的输入雷图下标，由本结果持有。
        int directReveals; // 单开或双击直接揭开的安全格数，零区展开不计。
        Cells<Words> flags; // 执行该招后的全部旗位，各组相同。
    };

    // move 是可执行的非空招法，返回单开、双击及插拔旗合计的点击数。
    int clicks(const Move &move);
    // 按揭格及数字分组，组内保留输入 ID 顺序。
    // 无成功分组时 groups 为空，直接揭格数为 0。
    template <int Words>
    void group(const Board::Geometry<Words> &geometry, const BoardState<Words> &boardState, const vector<KnownLayout<Words>> &boards,
              span<const int> layouts, const Move &move, Result<Words> &result);
    // layouts 是符合当前观测的非空雷图 ID 序列，影响同分招法先后。覆写 moves。
    template <int Words>
    void generate(const Board::Geometry<Words> &geometry, const BoardState<Words> &boardState, const vector<KnownLayout<Words>> &boards,
                  const vector<int> &layouts, Stage stage, vector<Move> &moves);

  private:
    template <int Words> struct Workspace;
    template <int Words> Workspace<Words> &getWorkspace();
    template <int Words> struct Target;
    template <int Words> struct Generation;
    template <int Words> struct Partition;
};

inline int Moves::clicks(const Move &move) {
    if (move.kind != Move::Kind::Chord && move.kind != Move::Kind::OpenAndChord) return 1;
    return 1 + (move.kind == Move::Kind::OpenAndChord) + std::popcount(move.addFlags) + std::popcount(move.removeFlags);
}

} // 命名空间 mss::thrp
