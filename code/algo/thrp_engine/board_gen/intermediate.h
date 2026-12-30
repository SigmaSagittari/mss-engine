#pragma once

#include "algo/thrp_engine/base/ratio.h"
#include "algo/thrp_engine/board_gen/eff_board_type.h"

namespace mss::thrp {

struct BoardDraw;

// 中级（16×16、40 雷，门槛 >= 160%）专用效率盘快速筛选通道。
// 内部全流程采用 4×64 位图（多级线性前筛 + 五层位平面双向贪心 + 局部悔棋替换 + 通用位图 DOM 复核）。
struct Intermediate {
    // 用 draw 发一张中级雷盘并判定是否达到 target；命中时填充 result（雷图、最大零区、3BV、dom）并返回 true。
    // 只要实际触发了精确 DOM 复核，无论是否命中都会递增 domCalls。
    bool tryBoard(BoardDraw &draw, Ratio target, bool verifyDom, EffBoardResult &result, long long &domCalls);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    template <class State>
    bool preScreen(State &state, Ratio target, int gateIndex, int *features);
    template <class State, class Bits>
    int localRepair(const State &state, Bits selected, Bits *chainAreas, int clicks, int goal);
    template <class State, class Bits>
    void fillResidualFeatures(const State &state, Bits selected, int bestClicks, int *features);
};

} // 命名空间 mss::thrp
