#include "algo/winrate_engine/bruteforce/bruteforce.h"
#include "algo/winrate_engine/bruteforce/search.h"

#include <algorithm>

#include "core/algorithm/neighbors.h"
#include "core/assert.h"
#include "core/compiler.h"
#include "core/datastructure/dynamic_bitset.h"

namespace mss::winrate {

void BruteForce::Config::hash(U128Hasher &hasher) const {
    hasher.mix(layoutLimit, threads, (int)rootMode, cacheMemoryLimit);
}

struct BruteForce::Workspace {
    DynamicBitset playable;
    vector<int> candidateAt;
    vector<int> roots;
    Search::Layouts layouts;
};

MSS_NOINLINE BruteForce::Workspace &BruteForce::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

bool BruteForce::solve(Position::State &position, Position::Pool &positions, const vector<probability::ObservedBoard::CellId> &requested,
                      const Config &config, Result &result) {
    result = Result();
    vector<Result::Move> &moves = result.moves;
    const long double ways = Position().countWays(position, positions);
    if (!config.accepts(ways)) return false;

    const int count = (int)(ways + 0.5L);
    const probability::ObservedBoard::Result &board = position.board;
    const probability::Basic::Result &basic = position.basic;
    auto &[playable, candidateAt, roots, layouts] = getWorkspace();
    vector<Search::Layouts::Candidate> &candidates = layouts.candidates;
    vector<int> &neighbors = layouts.neighbors;
    candidates.clear();
    neighbors.clear();
    candidateAt.resize(board.cells.rows() * board.cells.cols());
    // 独立调用时，概率必雷可能还没有写回 Basic。-2 表示布局回调省略的固定雷。
    std::fill_n(candidateAt.data, candidateAt.size, -1);
    const Position::ProbabilityResult probability = Position().analyzeProbability(position, positions);
    int minesPerLayout = board.totalMines - basic.mineSum;
    playable.resize(candidateAt.size);
    playable.clear();
    bool safe = false;
    auto collect = [&](int cell, long double mine) {
        if (mine == 1.0L) {
            candidateAt[cell] = -2;
            --minesPerLayout;
        } else {
            safe |= mine == 0.0L;
            playable.set(cell);
        }
    };
    probability.boxes.frontierCells(positions.probabilities, position.structure, collect);
    basic.tCells([&](int cell) { collect(cell, probability.boxes.tCellProbability); });
    basic.safeCells([&](int cell) { collect(cell, 0.0L); });
    // 两局皆无必安时，去掉固定雷后两组雷位互补。第二组的最小雷位就是首局最小安全格。
    if (count == 2 && !safe && !requested.size && config.rootMode == Config::RootMode::Best) {
        int first = -1;
        bool complete = Position().enumerate(position, positions, config.layoutLimit - 1, [&](const vector<int> &mines) {
            first = *std::min_element(mines.data, mines.data + mines.size);
        });
        if (!complete) return false;
        result.layouts = count;
        result.nodes = 1;
        moves.push_back({first, 1});
        return true;
    }
    playable.forEachSetBit([&](int cell) {
        candidateAt[cell] = candidates.size;
        candidates.push_back({cell, 0, 0, 0});
    });
    roots.clear();
    if (requested.size) {
        for (int i = 0; i < requested.size; ++i) {
            const int candidate = candidateAt[requested[i]];
            if (candidate >= 0) roots.push_back(candidate);
        }
        if (!roots.size) {
            result.layouts = count;
            for (int i = 0; i < requested.size; ++i) moves.push_back({requested[i], 0});
            return true;
        }
        // 继续按盘面顺序处理同分首招。
        std::sort(roots.data, roots.data + roots.size);
    } else if (config.rootMode == Config::RootMode::All) {
        for (int i = 0; i < candidates.size; ++i) roots.push_back(i);
    }
    const int candidateCount = candidates.size;
    if (!candidateCount) {
        result.layouts = count;
        result.nodes = 1;
        return true;
    }
    for (int candidate = 0; candidate < candidateCount; ++candidate) {
        const probability::ObservedBoard::CellId cell = candidates[candidate].cell;
        const int offset = neighbors.size;
        unsigned char fixedMines = 0;
        const auto [row, col] = board.pos(cell);
        forEachAdjacent(row, col, board.cells.rows(), board.cells.cols(), [&](int r, int c) {
            const int linked = candidateAt[board.id(r, c)];
            fixedMines += linked == -2 || basic.marks[r][c] == probability::Basic::Mark::F;
            if (linked >= 0) neighbors.push_back(linked);
        });
        candidates[candidate] = {cell, offset, (unsigned char)(neighbors.size - offset), fixedMines};
    }

    layouts.mineMasks.resize(count, (candidateCount + 63) / 64, 0);
    int index = 0;
    const Cancellation::Check check;
    const bool complete = Position().enumerate(position, positions, config.layoutLimit - 1, [&](const vector<probability::ObservedBoard::CellId> &mines) {
        assert_(index < count, "暴力求解枚举的布局数超过预期");
        assert_(mines.size == minesPerLayout, "暴力求解枚举的未确定雷数与盘面不一致");
        unsigned long long *mask = layouts.mineMasks[index++];
        for (int i = 0; i < mines.size; ++i) {
            const int candidate = candidateAt[mines[i]];
            assert_(candidate >= 0, "暴力求解枚举的雷位不在候选格中");
            mask[candidate / 64] |= 1ULL << (candidate % 64);
        }
    });
    if (!check.running()) return false;
    assert_(complete, "暴力求解接管后枚举布局超出上限");
    assert_(index == count, "暴力求解的枚举布局数与计数不一致");
    result.layouts = count;
    result.nodes = Search().solve(layouts, roots, config, moves);
    if (!check.running()) { result = Result(); return false; }
    for (int i = 0; i < requested.size; ++i)
        if (candidateAt[requested[i]] < 0) moves.push_back({requested[i], 0});
    // 同分保留首个可点格。
    int best = 0;
    for (int i = 0; i < moves.size; ++i) {
        if (moves[i].wins > best) {
            best = moves[i].wins;
            result.recommended = i;
        }
    }
    return true;
}

} // 命名空间 mss::winrate
