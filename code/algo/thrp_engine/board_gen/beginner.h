#pragma once

#include "algo/thrp_engine/base/ratio.h"
#include "algo/thrp_engine/board_gen/eff_board_type.h"

namespace mss::thrp {

struct BoardDraw;

// 初级（9×9、10 雷）专用效率盘快速筛选通道。
// 内部结合全枚举最小击数下界、线性粗筛与双向双击链合并贪心，未达标且开启 verifyDom 时调用精确 DOM。
struct Beginner {
    // 用 draw 发一张初级雷盘并判定是否达到 target；命中时填充 result（雷图、最大零区、3BV、dom）并返回 true。
    // 只要实际触发了精确 DOM 复核，无论是否命中都会递增 domCalls。
    bool tryBoard(BoardDraw &draw, Ratio target, bool verifyDom, EffBoardResult &result, long long &domCalls);

  private:
    struct Workspace;
};

} // 命名空间 mss::thrp
