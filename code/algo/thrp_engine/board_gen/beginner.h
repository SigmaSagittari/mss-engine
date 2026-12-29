#pragma once

#include "algo/thrp_engine/board_gen/eff_board_gen.h"

namespace mss::thrp {

// 初级 9×9、10 雷，格号从左上角起按行排列。
struct Beginner {
    struct Board {
        unsigned long long mines[2];

        Board() : mines{} {}
    };

    // 调用方已发好一盘。先尝试在预算内覆盖未随零区打开的数字，不能判定时按配置交给 DOM。
    bool solve(const Board &board, const EffBoardGen::Config &config, EffBoardGen::Result &result);

  private:
    struct Workspace;
};

} // 命名空间 mss::thrp
