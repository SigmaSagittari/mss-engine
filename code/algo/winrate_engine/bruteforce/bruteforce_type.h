#pragma once

#include <algorithm>

#include "algo/probability_engine/observed_board/observed_board.h"
#include "core/algorithm/rng.h"
#include "core/datastructure/flat_hashtable.h"
#include "core/datastructure/span.h"

namespace mss::winrate {

struct BruteForceType {
    struct Result {
        struct Move {
            probability::ObservedBoard::CellId cell;
            int wins; // 此首招下按最优后续可赢的布局数。
        };

        int layouts; // 胜率分母。
        long long nodes; // 含已结束的工作线程。
        vector<Move> moves;

        Result() : layouts(0), nodes(0) {}
    };

    struct Cache {
        FlatHashTable<U128, int, U128Hash> values; // 正数是胜线数，负数的绝对值是胜线数上界。
        void tightenUpper(U128 key, int upper, int layouts);
    };

    // 布局和候选的公共存储，由枚举阶段持有，两后端按相同编号读取。
    struct Layouts {
        struct Candidate {
            probability::ObservedBoard::CellId cell;
            int neighborFirst; // neighbors 中本格相邻候选编号的起点。
            unsigned char neighborCount, fixedMines; // 0 至 8。fixedMines 已知且不属候选。
        };

        vector<Candidate> candidates;
        vector<int> neighbors;
        vector<int> mineCandidates; // 按布局编号连续拼接，每段恰有 minesPerLayout 个候选雷编号。
        int minesPerLayout;
        vector<unsigned long long> hashes; // 与布局行对齐。

        Layouts() : minesPerLayout(0) {}

        int count() const { return hashes.size; }
        int candidateCount() const { return candidates.size; }
        span<const int> mines(int layout) const {
            if (minesPerLayout == 0) return {};
            return {mineCandidates.data + (long long)layout * minesPerLayout, minesPerLayout};
        }

        // ids 是当前子局面的布局行号。顺序变化不影响键。
        U128 key(span<const int> ids) const;
    };
};

inline U128 BruteForceType::Layouts::key(span<const int> ids) const {
    const unsigned long long count = ids.size;
    U128 value{count, count};
    for (int id : ids) {
        value.lo += hashes[id];
        value.hi ^= hashes[id];
    }
    value.lo = splitmix64(value.lo);
    return value;
}

inline void BruteForceType::Cache::tightenUpper(U128 key, int upper, int layouts) {
    if (upper <= 0 || upper >= layouts) return;
    if (int *old = values.find(key)) {
        if (*old < 0) *old = std::max(*old, -upper);
    } else values[key] = -upper;
}

} // 命名空间 mss::winrate
