#pragma once

#include "core/datastructure/hash.h"

namespace mss::probability {

// ShapeSolver 的调用方参数；GraphSolver 直接用这份配置，不反向依赖 ShapeSolver。
struct ShapeSolverConfig {
    enum class Order {
        Adjacent, // 只按相邻关系贪心，开销最低。
        Window3,  // 比较局部三步窗口，开销略高。
        SA,       // 模拟退火，开销最高。
        Auto,     // 组合 Adjacent 与 Window3。
        AutoSA,   // Auto 仍不理想时追加 SA。
    };

    // Graph 的消元顺序；analyze 和 observe 共用。
    Order order;

    void hash(U128Hasher &hasher) const;
};

} // 命名空间 mss::probability
