#pragma once

#include <chrono>
#include <functional>

#include "core/datastructure/hash.h"
#include "core/datastructure/grid.h"
#include "core/datastructure/vector.h"

namespace mss {

// 从给定种子开始抽盘，找出达到目标效率的盘面及开局。
struct EffOpening {
    struct Config {
        double target; // 有限的正 ThrP 门槛，单位为百分数，例如 160 表示 160%。
        int extraClicks; // 0 时跳过精确复核；正数为触发复核容许的额外点击。
    };

    struct Result {
        bool found;
        Grid<char> minefield; // 成功时每格 0 或 1，未找到时为空。
        vector<int> opening; // 最大零区的行优先格号，大小并列时取起始格号最小的零区。
        U128 seed; // 最后一次抽盘使用的种子。
        U128 nextSeed; // 紧随最后一次抽盘的种子，可用于继续查找。
        int attempts, domCalls; // 已抽盘数及其中进入精确复核的盘数。

        Result() : found(false), seed{}, nextSeed{}, attempts(0), domCalls(0) {}
    };

    struct Estimate {
        int threeBV;
        int clicks; // 从空盘打完的可实现点击数，包含插旗和双击。
    };

    // 在已生成的 0/1 雷图上试八种扫描顺序。效率严格超过 targetPercent 即停止，否则返回最少的模拟点击数。
    // 雷图行列和百分数均为正。没有零区时用逐格单开作为上界。
    Estimate estimate(const Grid<char> &mines, int targetPercent);

    // rows、cols 为正，mines 在 0 至格数之间；启用精确复核时最多 512 格。
    // 至少抽一盘。每次拒绝后以已抽盘数和查找耗时调用 stop，返回 true 即停。
    // 耗时从几何准备完毕起算。覆写调用方持有的 result，复用其中的盘面和开局容量。
    // stop 须可调用，在函数返回前有效，且不可在同线程再次调用 find 或 estimate。
    void find(int rows, int cols, int mines, U128 seed, const Config &config, Result &result,
              const std::function<bool(int, std::chrono::steady_clock::duration)> &stop);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    struct Search;
    template <bool identity> struct Simulation;
};

} // 命名空间 mss
