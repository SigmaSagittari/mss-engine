#pragma once

#include "core/cancellation.h"

#include <cstdint>

#include "core/datastructure/vector.h"
#include "game/position.h"

namespace mss::winrate {

// 只有合法布局数低于配置上限时，才枚举布局并交给精确后端。
struct BruteForce {
    struct Config {
        enum class RootMode { Best, All };

        int layoutLimit; // 正数，严格小于该值才接管。
        int threads; // 原生并行的线程上限，含调用线程。
        RootMode rootMode; // 自动选招时的评分范围，指定格只评指定首招。
        std::uint64_t cacheMemoryLimit; // 胜线缓存动态存储的字节上限，所有线程共用，0 不限。

        bool accepts(long double ways) const { return ways > 0 && ways < layoutLimit; }
        void hash(U128Hasher &hasher) const;
    };

    struct Result {
        struct Move {
            probability::ObservedBoard::CellId cell;
            int wins; // 此首招下按最优后续可赢的布局数。
        };

        int layouts; // 胜率分母。
        long long nodes; // 含已结束的工作线程。
        vector<Move> moves;
        int recommended; // moves 中的下标，无可推荐格时为 -1。

        Result() : layouts(0), nodes(0), recommended(-1) {}
    };

    // requested 为空按配置求解，否则交付指定格的分数，后续仍可全盘选招。
    // 指定格须为盘内未揭格。可点格按格号升序返回，指定的确定雷按输入顺序附在末尾，计零胜线且不参与推荐。
    // 局面须合法，返回是否接管。无论哪条路径都覆写 result。
    bool solve(Position::State &position, Position::Pool &positions, const vector<probability::ObservedBoard::CellId> &requested,
               const Config &config, Result &result);
    template <class KeepRunning>
    bool solve(Position::State &position, Position::Pool &positions, const vector<probability::ObservedBoard::CellId> &requested,
               const Config &config, Result &result, KeepRunning &&keepRunning) {
        if (!keepRunning()) return false;
        Cancellation task(keepRunning);
        const bool accepted = solve(position, positions, requested, config, result);
        return accepted && !task.cancelled();
    }

  private:
    struct Search;
    struct Workspace;
    Workspace &getWorkspace();
};

} // 命名空间 mss::winrate
