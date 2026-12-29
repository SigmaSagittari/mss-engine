#pragma once

#include "algo/thrp_engine/base/ratio.h"

namespace mss::thrp {

// 高级 16×30、99 雷。线性估计只用于淘汰，达标须有可实现的击数上界或经 DOM 复核。
struct Expert {
    struct Board {
        // 危险：每盘覆盖，省去重复清零。发盘先写满 16 行，低 30 位从左到右，高两位为零。
        // screen 写满零格、孤立格、特征和筛选档位。
        unsigned mines[16], zeros[16], isolated[16];
        int features[20], band;
        // 危险：省去每方向清零。模拟按最优方向的扫描顺序写入 count 和前 count 个双击中心的行优先格号。
        unsigned short centres[480];
        int count;
    };
    enum class Decision { Accept, Reject, Verify };

    // 目标至少为 130%，按不高于目标的最近一档筛选。
    bool screen(Board &board, Ratio target);
    // 对已过预筛且八方向均未达标的盘移动双击中心，改写 centres。每盘只调用一次。
    // first、best、sum 分别为首方向击数、最小击数、八方向击数之和。budget 为实际目标的击数预算。
    Decision refine(Board &board, int threeBV, int first, int best, int sum, int budget);

  private:
    int improve(Board &board, int budget, int &initial);
};

} // 命名空间 mss::thrp
