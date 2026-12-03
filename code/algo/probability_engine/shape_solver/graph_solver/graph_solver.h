#pragma once

#include "algo/probability_engine/shape_solver/shape_solver_config.h"
#include "algo/probability_engine/shape_solver/shape_solver_type.h"
#include "algo/probability_engine/structure/structure.h"
#include "core/datastructure/vector.h"
#include "core/datastructure/vector_pool.h"

namespace mss::probability {

// 大 Shape 的 frontier DP 后端。结果直接使用 ShapeSolverType 的共享类型。
struct ShapeSolverGraph {
    ShapeSolverType::Distribution analyze(const Structure::Shape &shape, const Structure::Pool::Shapes &shapes, ShapeSolverType::Boxes boxes, const ShapeSolverConfig &config, vectorPool<long double> &values);
    // 结果完整覆写，values 由结果自己持有。
    void observe(const Structure::Shape &shape, const Structure::Pool::Shapes &shapes, ShapeSolverType::Boxes boxes, const vector<int> &adjacentBoxCells, Structure::BoxId xBox, const ShapeSolverConfig &config, ShapeSolverType::Observed &result);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    template <typename Layer, typename Step>
    void advanceDistribution(const Layer &current, const Step &plan, Layer &next);
    template <typename Layer, typename Step>
    void advanceObservation(const Layer &current, const Step &plan, Layer &next, int adjacent, Structure::BoxId xBox);
};

} // 命名空间 mss::probability
