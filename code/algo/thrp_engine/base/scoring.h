#pragma once

#include "algo/thrp_engine/base/ratio.h"

namespace mss::thrp {

struct Scoring {
    struct Config {
        enum class Mode { ThrP, Eff, Ceff };

        Mode mode;
    };

    struct Board {
        int rows, cols, mines;
        int threeBV;
    };

    // 将 ThrP 比值门槛换算为允许的最大总击数。门槛为 0 时返回 -1，表示不限。
    int budget(int threeBV, Ratio minThrP) const;
    // 按终局有效总击数计分，未达门槛计零。仅 Ceff 使用尺寸、雷数对应的评分表。
    long double score(const Config &config, const Board &board, int clicks, Ratio minThrP) const;

  private:
    struct Workspace;
    bool belowEight(int height, int width, int mines) const;
    long double ceff(const Board &board, long long scaled, long long clicks) const;
};

} // 命名空间 mss::thrp
