#pragma once

#include "algo/thrp_engine/thrp_type.h"
#include "algo/probability_engine/basic/basic.h"
#include "core/datastructure/vector.h"

namespace mss {

// 从已知观测建立雷位约束，并按固定顺序枚举或排列合法雷图。
struct ThrPConstraints {
    template <int Words> struct Equation {
        ThrPCells<Words> unknown;
        std::uint8_t demand;
    };

    template <int Words> struct Result {
        ThrPCells<Words> fixedMines;
        ThrPCells<Words> unknown;
        int remainingMines;
        vector<std::uint8_t> digits; // 按格号保存揭示数字，9 为尚未揭开。
        vector<std::uint16_t> cells;
        vector<Equation<Words>> equations;
    };

    // geometry 和 basic 对应同一有解 board，返回独立持有的方程、变量顺序和揭示数字。
    template <int Words> Result<Words> build(const ThrPGeometry<Words> &geometry, const ObservedBoard::Result &board, const Basic::Result &basic);
    // fixed 是所有雷图中同值的待定格，newMines 是其中为雷的格。返回保留其余变量顺序的新约束。
    template <int Words> Result<Words> reduce(const Result<Words> &constraints, const ThrPCells<Words> &fixed, const ThrPCells<Words> &newMines);
    // 依变量顺序逐格先安后雷。回调借用一张完整雷图，引用只在该次回调内有效，回调中不能重入同尺寸枚举。
    template <int Words> void forEach(const Result<Words> &constraints, ThrPObserver<ThrPCells<Words>> visit);
    // layouts 全部满足 constraints。按 forEach 的枚举顺序原地排序，不改变每张雷图的余击或 3BV。
    template <int Words> void sort(const Result<Words> &constraints, vector<ThrPLayout<Words>> &layouts);

  private:
    template <int Words> struct Workspace;
    template <int Words> Workspace<Words> &getWorkspace();
};

} // 命名空间 mss
