#pragma once

#include "algo/thrp_engine/base/ratio.h"
#include "algo/thrp_engine/board_gen/eff_board_type.h"

namespace mss::thrp {

struct BoardDraw;

// 高级 16×30、99 雷。先用行位图筛选，找到可行打法或需要精确复核时才展开雷图。
struct Expert {
    // 用 draw 发一张高级雷盘并判定是否达到 target；命中时填充 result（雷图、最大零区、3BV、dom）并返回 true。
    // 只要实际触发了精确 DOM 复核，无论是否命中都会递增 domCalls。
    bool tryBoard(BoardDraw &draw, Ratio target, bool verifyDom, EffBoardResult &result, long long &domCalls);

  private:
    bool screen(const unsigned *mines, Ratio target);
};

} // 命名空间 mss::thrp
