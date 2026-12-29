#pragma once

#include "algo/thrp_engine/base/ratio.h"
#include "algo/thrp_engine/board_gen/eff_board_type.h"

namespace mss::thrp {

struct BoardDraw;

// 高级（16×30、99 雷，门槛 >= 130%）专用效率盘快速筛选通道。
// 内部采用 16×32 行位图线性预筛 + 8 方向模拟（保留 9 击余量）+ 3 轮局部中心微调 + 线性后筛与精确 DOM 复核。
struct Expert {
    // 用 draw 发一张高级雷盘并判定是否达到 target；命中时填充 result（雷图、最大零区、3BV、dom）并返回 true。
    // 只要实际触发了精确 DOM 复核，无论是否命中都会递增 result.domCalls。
    bool tryBoard(BoardDraw &draw, Ratio target, bool verifyDom, EffBoardResult &result);

  private:
    struct Workspace;
    template <class Board>
    bool screen(Board &board, Ratio target);
    template <class Board>
    int improve(Board &board, int budget, int &initial);
};

} // 命名空间 mss::thrp
