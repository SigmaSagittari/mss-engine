#pragma once

#include "algo/probability_engine/shape_solver/shape_solver_type.h"
#include "algo/probability_engine/structure/structure.h"
#include "core/datastructure/vector.h"
#include "core/datastructure/vector_pool.h"

namespace mss::probability {

// 大 Shape 的 frontier DP 后端。结果直接使用 ShapeSolverType 的共享类型。
struct ShapeSolverGraph {
    ShapeSolverType::Distribution analyze(const Structure::Instance &instance, const Structure::Pool &pool, vectorPool<long double> &values);
    // 结果完整覆写，values 由结果自己持有。
    void observe(const Structure::Instance &instance, const Structure::Pool &pool, const vector<int> &adjacentBoxCells, Structure::BoxId xBox, ShapeSolverType::Observed &result);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    template <typename Graph>
    void propagatePrefixes(Graph &graph, int step, int boxSize, int states);
    template <typename Graph>
    void accumulateExpectations(Graph &graph, ShapeSolverType::Boxes boxes, const vector<Structure::BoxId> &order, long double *moments);
};

} // 命名空间 mss::probability
