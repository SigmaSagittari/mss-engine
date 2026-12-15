#pragma once

#include "core/datastructure/vector.h"
#include "game/position.h"

namespace mss::winrate {

// 查找必安格。返回是否找到，并覆写输出。
struct Safe {
    struct Result {
        vector<probability::ObservedBoard::CellId> cells; // 全部必安格，按格号递增。
    };

    // 基础推理已找到必安格时直接交付，跳过概率分析。
    bool recommend(Position::State &position, Position::Pool &positions, vector<probability::ObservedBoard::CellId> &cells);
    // 合并基础推理和概率分析得出的全部必安格。
    bool analyze(Position::State &position, Position::Pool &positions, Result &result);
};

} // 命名空间 mss::winrate
