#pragma once

#include <algorithm>

#include "game/position.h"

namespace mss {

// 按约束组件、等价格组及行优先格号枚举，每张相容雷图调用一次 emit。
// 调用者复用 layout 和暂存数组。回调同步借用雷图，返回后内容可变。
struct CompatibleLayouts {
    template <typename Emit>
    void enumerate(const Position::State &position, const Position::Pool &positions,
                   probability::ShapeSolver::AssignmentPool &assignments, Grid<char> &layout,
                   vector<probability::ShapeSolver::Assignments> &solutions, vector<int> &freeCells,
                   vector<int> &suffixMin, vector<int> &suffixMax, const Emit &emit) {
        using ShapeSolver = probability::ShapeSolver;
        using Structure = probability::Structure;
        const Structure::Pool::Instances &instances = positions.structure.instances;
        const int count = position.structure.instanceIds.size;
        solutions.resize(count);
        freeCells.resize(0);
        suffixMin.resize(count + 1);
        suffixMax.resize(count + 1);
        position.basic.tCells([&](int cell) { freeCells.push_back(cell); });
        for (int i = 0; i < 256; ++i) layout[0][i] = position.basic.marks[0][i] == probability::Basic::Mark::F;
        suffixMin[count] = 0;
        suffixMax[count] = freeCells.size;
        for (int i = count - 1; i >= 0; --i) {
            const Structure::Instance &instance = instances.list[position.structure.instanceIds[i]];
            solutions[i] = ShapeSolver().assignments(instance, assignments);
            int least = 256, most = 0;
            for (const ShapeSolver::Assignment &entry : assignments.storage.entries.span(solutions[i].entries)) {
                least = std::min(least, entry.mineCount);
                most = std::max(most, entry.mineCount);
            }
            suffixMin[i] = suffixMin[i + 1] + least;
            suffixMax[i] = suffixMax[i + 1] + most;
        }
        const auto free = [&]<typename Self>(const Self &self, int first, int remaining) -> void {
            if (!remaining) {
                emit(layout);
                return;
            }
            for (int i = first; i <= (int)freeCells.size - remaining; ++i) {
                layout[0][freeCells[i]] = 1;
                self(self, i + 1, remaining - 1);
                layout[0][freeCells[i]] = 0;
            }
        };
        const auto blocks = [&]<typename Self>(const Self &self, int index, int remaining) -> void {
            if (index == count) {
                free(free, 0, remaining);
                return;
            }
            const Structure::Instance &instance = instances.list[position.structure.instanceIds[index]];
            const ShapeSolver::Assignments &solution = solutions[index];
            for (const ShapeSolver::Assignment &entry : assignments.storage.entries.span(solution.entries)) {
                const int left = remaining - entry.mineCount;
                if (left < suffixMin[index + 1] || left > suffixMax[index + 1]) continue;
                const auto boxes = [&]<typename BoxSelf>(const BoxSelf &recur, int box) -> void {
                    if (box == solution.boxCount) {
                        self(self, index + 1, left);
                        return;
                    }
                    const vectorPool<int>::vector cells = instances.boxes.span(instance.boxes)[box];
                    const int mines = assignments.storage.boxMines.data[solution.boxMines.offset + entry.boxMinesOffset + box];
                    const auto choices = [&]<typename CellSelf>(const CellSelf &select, int first, int needed) -> void {
                        if (!needed) {
                            recur(recur, box + 1);
                            return;
                        }
                        for (int i = first; i <= (int)cells.count - needed; ++i) {
                            const int cell = instances.cells.data[cells.offset + i];
                            layout[0][cell] = 1;
                            select(select, i + 1, needed - 1);
                            layout[0][cell] = 0;
                        }
                    };
                    choices(choices, 0, mines);
                };
                boxes(boxes, 0);
            }
        };
        blocks(blocks, 0, position.board.totalMines - position.basic.mineSum);
    }
};

} // 命名空间 mss
