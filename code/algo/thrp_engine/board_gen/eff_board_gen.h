#pragma once

#include <functional>

#include "algo/thrp_engine/base/ratio.h"
#include "algo/thrp_engine/board_gen/eff_board_type.h"

namespace mss::thrp {

struct BoardDraw;

// 从均匀随机雷图中连续找盘。预筛可能漏掉好盘，只有能证明达到目标的盘才交给调用方。
struct EffBoardGen {
    struct Config {
        Ratio target;
        bool verifyDom; // 允许用精确 DOM 复核。关闭时只接受已找到达标打法的盘。
    };

    using Result = EffBoardResult;

    struct Progress {
        long long attempts;
        long long domCalls;
    };

    struct Callbacks {
        // 逐盘交付，可交换取走 mines 和 opening。返回 true 继续，false 停止全部线程。
        std::function<bool(Result &)> onHit;
        std::function<bool()> keepRunning; // 工作线程可并发查询，返回 false 取消整批。
        std::function<void(const Progress &)> onProgress; // 与 onHit 串行，退出前补齐所有线程的累计进度。
    };

    // attemptBudget 是全体线程的尝试上限，0 表示不限。Wasm 始终单线程。
    // 返回下一批起点。单线程取消时重试未完成的盘，多线程各用独立种子，不保证交付顺序。
    U128 find(int rows, int cols, int mines, U128 seed, const Config &config, int threads, int attemptBudget,
              const Callbacks &callbacks);

  private:
    bool tryOnce(int rows, int cols, int mines, BoardDraw &draw, const Config &config, Result &result, long long &domCalls);
};

} // 命名空间 mss::thrp
