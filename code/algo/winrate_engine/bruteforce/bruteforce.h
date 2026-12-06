#pragma once

#include "algo/winrate_engine/bruteforce/bruteforce_multimask.h"
#include "algo/winrate_engine/bruteforce/bruteforce_normal.h"
#include "game/position.h"

namespace mss::winrate {

// 只有合法布局数低于配置上限时，才枚举布局并交给精确后端。
struct BruteForce {
    struct Config {
        enum class RootMode { Best, All };

        int layoutLimit; // 正数，严格小于该值才接管。
        int threads; // 原生并行的线程上限，含调用线程。
        RootMode rootMode; // 自动选招时的评分范围，指定格沿用全算再筛。
    };

    // requested 为空按配置求解，否则交付指定格的分数，后续仍可全盘选招。
    // 返回是否接管。无论哪条路径都覆写 result。
    bool solve(Position::State &position, Position::Pool &positions, const vector<probability::ObservedBoard::CellId> &requested,
               const Config &config, BruteForceType::Result &result);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    template <typename Assignments>
    int enumerate(const probability::Structure::Pool::Instances &instances, const Assignments &assignments,
                  const vector<int> &candidateAt, const vector<int> &freeCells, vector<int> &placed, BruteForceType::Layouts &layouts);
};

} // 命名空间 mss::winrate
