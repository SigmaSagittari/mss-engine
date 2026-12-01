#pragma once

#include "algo/thrp_engine/thrp_type.h"

namespace mss {

// 暴力搜索共享的单张雷图。digits 只填充盘面的有效格，雷格记作 9。
template <int Words> struct ThrPStrategyBoard {
    ThrPCells<Words> mines;
    ThrPCells<Words> zeros;
    std::uint8_t digits[Words * 64];
};

} // 命名空间 mss
