#pragma once

#include "test/benchmark/performance.h"
#include "test/correctness/thrp_progress.h"

namespace test {

inline void harness() {
    correctness::thrpProgress();
    benchmark::lowRiskPerformance();
}

} // 命名空间 test
