#pragma once

#include "algo/winrate_engine/bruteforce/bruteforce_type.h"

namespace mss::winrate {

// 使用定宽雷位掩码，原生可并行评分首招。
struct BruteForceMultimask {
    // 候选数在 1 至 512 内。返回前等待内部线程完成并覆写 result。
    void solve(const BruteForceType::Layouts &layouts, bool scoreAll, int threads, BruteForceType::Result &result);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    template <typename Mask> struct Kernel;
};

} // 命名空间 mss::winrate
