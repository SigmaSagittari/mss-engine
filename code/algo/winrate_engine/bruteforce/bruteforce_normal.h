#pragma once

#include "algo/winrate_engine/bruteforce/bruteforce_type.h"

namespace mss::winrate {

// 按揭示数字分桶的精确后端，支持超出定宽掩码的候选数。
struct BruteForceNormal {
    // 布局编号与候选编号均来自 layouts。覆写 result。
    void solve(const BruteForceType::Layouts &layouts, bool scoreAll, BruteForceType::Result &result);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    template <bool All, bool IsRoot, typename Board, typename Layers>
    int search(const BruteForceType::Layouts &layouts, span<const int> ids, int need, int depth, Board &board, Layers &layers,
               BruteForceType::Cache &cache, FlatHashTable<U128, int, U128Hash> &groups, BruteForceType::Result &result);
};

} // 命名空间 mss::winrate
