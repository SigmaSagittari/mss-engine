#pragma once

#include <atomic>
#include <random>
#include <type_traits>

#include "algo/thrp_engine/board.h"
#include "core/datastructure/grid.h"

namespace mss {

template <int Cols> struct Splitting {
    using Count = unsigned long long;
    static_assert(Cols == 16 || Cols == 30);
    static constexpr int cells = 16 * Cols, mineCount = Cols == 16 ? 40 : 99;
    static constexpr int words = (cells + 63) / 64;
    static constexpr int initial = Cols == 16 ? 22 : 11;
    using Mask = thrp::Cells<words>;

    struct Score {
        int bv, clicks;
        bool above(int gate) const { return 1000 * bv > gate * clicks; }
    };

    struct Layout {
        Mask mines;
        std::conditional_t<(cells <= 256), unsigned char, unsigned short> order[cells];
        Score score;
    };

    struct Tree {
        Count seed, nodes, firstBinary, calls, shortcuts, survivors[256];
        Tree(Count value) : seed(value), nodes(0), firstBinary(0), calls(0), shortcuts(0), survivors{} {}
    };

    // 每次推进一次换雷或结算节点，换雷中途也能暂停。target 为零时统计所有叶子，否则在首次达到目标层时收集达标盘。
    // 叶子只在 emit 回调内有效。finished 表示本树全部处理完成。
    Splitting();
    int gateAt(int depth) const;
    struct Leaf {
        const Layout &board;
        Count node, parent;
        int depth, binary;
    };
    template <typename Stop, typename Emit>
    void run(Tree &tree, Count limit, double target, std::atomic<Count> &calls, Stop stop, Emit emit) {
        do {
            const int current = depth;
            if (advance(tree, limit, target, calls)) {
                const Frame &frame = stack[current];
                emit(Leaf{frame.board, frame.node, current ? stack[current - 1].node : 0, current, frame.binary});
            }
        } while (depth && !stop());
    }
    bool finished() const { return depth == 0; }

  private:
    struct Frame {
        Layout board;
        Count node;
        int remaining, binary;
    };
    thrp::Board::Geometry<words> geometry;
    Grid<char> grid;
    std::mt19937_64 rng;
    Frame stack[256];
    int depth, swaps;
    Score evaluate(const Mask &mines, int gate, Tree &tree, std::atomic<Count> &calls);
    bool advance(Tree &tree, Count limit, double target, std::atomic<Count> &calls);
};

} // 命名空间 mss
