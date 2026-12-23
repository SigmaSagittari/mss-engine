#pragma once

#include "files.h"
#include "order.h"
#include "game/position.h"
#include "core/compiler.h"
#include "core/algorithm/neighbors.h"

namespace mss::dom_sampler {

struct Condition {
    static constexpr int exactBelow = 8192;

    // 只从已揭格恢复公开数字。实旗不提供相容约束。
    void observe(const Root &root, probability::ObservedBoard::Result &board) {
        using Cell = probability::ObservedBoard::CellState;
        board.cells.fill(Cell::Hidden);
        root.revealed.forEachSetBit([&](int cell) {
            int digit = 0;
            forEachAdjacent(cell / 16, cell % 16, 16, 16, [&](int row, int col) {
                digit += root.mines.test(row * 16 + col);
            });
            board.cells[0][cell] = (Cell)digit;
        });
    }

    // 从原始公开状态推导全部确定格。推导出的事实已被公开约束蕴含。
    void order(Position::State &position, Position::Pool &positions, Order &result) {
        using Mark = probability::Basic::Mark;
        using Cell = probability::ObservedBoard::CellState;
        using Change = probability::ObservedBoard::Delta::Change;
        Position solver;
        const Position::ProbabilityResult probability = solver.analyzeProbability(position, positions);
        bitMask<4> initial;
        Workspace &workspace = getWorkspace();
        vector<Change> &test = workspace.test;
        test.resize(1);
        for (int cell = 0; cell < 256; ++cell) {
            const Mark mark = position.basic.marks[0][cell];
            if (mark == Mark::F || mark == Mark::S) {
                initial.set(cell);
                continue;
            }
            const long double p = probability::Probability().mineProbability(probability.boxes, positions.probabilities, cell,
                                                                          position.basic, position.structure);
            if (p != 0 && p != 1) continue;
            // 概率接口会把接近 1 的概率截为 1。反向赋值无解才视为已定。
            test[0] = {cell, Cell::Hidden, p == 1 ? Cell::ForcedSafe : Cell::ForcedMine};
            if (solver.countWays(position, test, positions) == 0) initial.set(cell);
        }
        result.build(initial);
    }

    probability::ObservedBoard::CellState assignment(const Root &root, int cell) {
        using Cell = probability::ObservedBoard::CellState;
        return root.mines.test(cell) ? Cell::ForcedMine : Cell::ForcedSafe;
    }

    // 前缀只设置未揭格的雷/安全状态，保留原始数字和玩家实旗。
    void apply(const Root &root, const Order &order, probability::ObservedBoard::Result &board) {
        for (int i = 0; i < root.prefix; ++i) {
            const int cell = order.cells[i];
            board.cells[0][cell] = assignment(root, cell);
        }
    }

private:
    struct Workspace {
        vector<probability::ObservedBoard::Delta::Change> test;
    };

    MSS_NOINLINE Workspace &getWorkspace() {
        static thread_local Workspace workspace;
        return workspace;
    }
};

} // 命名空间 mss::dom_sampler
