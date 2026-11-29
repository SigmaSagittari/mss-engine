#pragma once

#include "algo/thrp_engine/thrp_type.h"
#include "algo/probability_engine/basic/basic.h"
#include "core/datastructure/vector.h"

namespace mss {

template <int Words> struct ThrPConstraints {
    struct Equation {
        ThrPCells<Words> unknown;
        std::uint8_t demand;
    };

    struct Result {
        ThrPCells<Words> fixedMines;
        ThrPCells<Words> unknown;
        int remainingMines;
        vector<std::uint8_t> digits; // 按格号保存揭示数字，9 为尚未揭开。
        vector<std::uint16_t> cells;
        vector<Equation> equations;
    };

    // basic 对应 board，且盘面已确认存在至少一种合法雷图。
    Result build(const ThrPGeometry<Words> &geometry, const ObservedBoard::Result &board, const Basic::Result &basic);
    // fixed 是所有雷图中同值的待定格，newMines 是其中确定为雷的格。
    Result reduce(const Result &constraints, const ThrPCells<Words> &fixed, const ThrPCells<Words> &newMines);
    // 按格号列表逐格先安后雷；每次回调接收一张完整雷图。
    void forEach(const Result &constraints, ThrPObserver<ThrPCells<Words>> visit);
    void sort(const Result &constraints, vector<ThrPLayout<Words>> &layouts);

  private:
    struct Workspace;
    Workspace &getWorkspace();
};

} // 命名空间 mss
