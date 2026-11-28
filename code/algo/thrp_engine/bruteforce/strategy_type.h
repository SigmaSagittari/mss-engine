#pragma once

#include "algo/thrp_engine/thrp_type.h"

namespace mss {

struct ThrPStrategyBoard {
    ThrPCells mines;
    ThrPCells zeros;
    std::uint8_t digits[ThrPBoard::cells];
};

} // 命名空间 mss
