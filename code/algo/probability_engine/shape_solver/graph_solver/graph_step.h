#pragma once

#include "algo/probability_engine/shape_solver/shape_solver_type.h"
#include "algo/probability_engine/structure/structure.h"
#include "core/cancellation.h"
#include "core/datastructure/vector.h"

namespace mss::probability {

// 大 Shape 的消元顺序和约束状态转移。分布与观测使用相同的逐层状态编号。
struct ShapeSolverGraphStep {
    struct Edge {
        int from, to; // 分别是本层和下一层内的状态编号。
        int mines; // 当前 Box 分到的雷数。
    };

    // 序列借用当前线程的工作区，只供本次同步求解逐步使用。同一线程再次准备时会覆盖它。
    struct Sequence;
    Sequence &prepareSteps(const Structure::Shape &shape, const Structure::Pool &pool, ShapeSolverType::Boxes boxes, vector<Structure::BoxId> &order);
    // 按 order 依次追加合法边，返回下一步的状态数。假设点击格安全时，对应 Box 的雷数上限减一。
    // 取消时返回 0，调用方丢弃本次序列和未完成的边。
    template <bool Cancellable>
    int makeStep(Sequence &sequence, Structure::BoxId box, int boxSize, int maxMines, vector<Edge> &edges, Cancellation *task);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    void makeOrder(const Structure::Shape &shape, const Structure::Pool::Shapes &shapes, ShapeSolverType::Boxes boxes, const Sequence &sequence, vector<Structure::BoxId> &order);
    void compareScans(const Structure::Pool::Instances &instances, ShapeSolverType::Boxes boxes, const Sequence &sequence, vector<Structure::BoxId> &order);
};

} // 命名空间 mss::probability
