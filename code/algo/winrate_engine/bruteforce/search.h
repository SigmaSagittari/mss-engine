#pragma once

#include "algo/winrate_engine/bruteforce/bruteforce.h"
#include "core/datastructure/grid.h"
#include "core/datastructure/span.h"

namespace mss::winrate {

// 布局编号贯穿整次精确搜索。线程共用只读布局，各自维护未揭格与递归临时存储。
struct BruteForce::Search {
    struct Layouts {
        struct Candidate {
            probability::ObservedBoard::CellId cell;
            int neighborFirst; // neighbors 中本格相邻候选编号的起点。
            unsigned char neighborCount, fixedMines; // 0 至 8。fixedMines 已知且不属候选。
        };

        vector<Candidate> candidates;
        vector<int> neighbors;
        vector<unsigned long long> hashes; // 按布局编号复用子集键的单项散列。
        Grid<unsigned long long> mineMasks; // 每行一个布局，低位对应小编号。
        Grid<unsigned char> reveals; // 行尾补齐到整字，便于并行统计八格的踩雷数。

        int count() const { return mineMasks.rows(); }
        int candidateCount() const { return candidates.size; }

        // ids 是当前子局面的布局行号。顺序变化不影响键。
        U128 key(span<const int> ids) const;
    };

    // roots 非空时逐个评分，空时只求最优首招。后续选择始终覆盖全部候选。
    long long solve(Layouts &layouts, const vector<int> &roots, const Config &config, vector<Result::Move> &moves);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    template <bool Single, bool Cancellable> struct Kernel;
};

} // 命名空间 mss::winrate
