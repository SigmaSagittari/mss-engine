#pragma once

#include "algo/thrp_engine/thrp_type.h"

namespace mss {

template <int Words> struct ThrPStrategyBoard {
    ThrPCells<Words> mines;
    ThrPCells<Words> zeros;
    std::uint8_t digits[Words * 64];
};

} // 命名空间 mss
