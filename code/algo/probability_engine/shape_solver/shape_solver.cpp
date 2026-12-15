#include "algo/probability_engine/shape_solver/shape_solver.h"

#include "algo/probability_engine/shape_solver/graph_solver/graph_solver.h"
#include "core/assert.h"

namespace mss::probability {

void ShapeSolverConfig::hash(U128Hasher &hasher) const {
    hasher.mix((int) order);
}

void ShapeSolver::DistributionPool::clear() {
    values.data.clear();
    list.clear();
    byShape.clear();
    byFreeCount.clear();
}

const ShapeSolver::Assignments &ShapeSolver::AssignmentPool::cached(Structure::ShapeId shape) const {
    const int *found = index.find(shape);
    assert_(found != nullptr, "ShapeSolver::AssignmentPool::cached: 指定形状的赋值尚未缓存");
    return list[*found];
}

void ShapeSolver::AssignmentPool::clear() {
    storage.boxMines.data.clear();
    storage.entries.data.clear();
    storage.order.data.clear();
    storage.groupStart.data.clear();
    storage.ways.data.clear();
    list.clear();
    index.clear();
}

ShapeSolver::DistributionId ShapeSolver::analyze(const Structure::Instance &instance, const Config &config, DistributionPool &pool) {
    if (const DistributionId *cached = pool.byShape.find(instance.shape))
        return *cached;
    const Structure::Pool &shapes = pool.shapes;
    const Structure::Shape &shape = shapes.shapes.list.data[instance.shape];
    const ShapeSolverType::Boxes boxes(shapes.instances.boxes.data.data + instance.boxes.offset, (int)instance.boxes.count);
    const Distribution distribution = boxes.size < graphThreshold
        ? ShapeSolverDfs().analyze(shape, shapes.shapes, boxes, pool.values)
        : ShapeSolverGraph().analyze(shape, shapes.shapes, boxes, config, pool.values);
    const DistributionId id = (DistributionId)pool.list.size;
    pool.list.push_back(distribution);
    pool.byShape.emplace(instance.shape, id);
    return id;
}

ShapeSolver::DistributionId ShapeSolver::analyzeFreeCells(int tCount, DistributionPool &pool) {
    if (const DistributionId *cached = pool.byFreeCount.find(tCount)) return *cached;
    // 自由格组合数由全局计算处理，前沿多项式为常数 1。
    const DistributionId id = pool.list.size;
    vectorPool<long double>::vector ways = pool.values.push_back();
    pool.values.push_back(ways, 1.0L);
    pool.list.push_back({ways, pool.values.push_back(), 0, 0, tCount});
    pool.byFreeCount.emplace(tCount, id);
    return id;
}

void ShapeSolver::observe(const Structure::Instance &instance, const Structure::Pool &shapes, const vector<int> &adjacentBoxCells, Structure::BoxId xBox, const Config &config, Observed &result) {
    const Structure::Shape &shape = shapes.shapes.list.data[instance.shape];
    const ShapeSolverType::Boxes boxes(shapes.instances.boxes.data.data + instance.boxes.offset, (int)instance.boxes.count);
    if (boxes.size < graphThreshold)
        ShapeSolverDfs().observe(shape, shapes.shapes, boxes, adjacentBoxCells, xBox, result);
    else
        ShapeSolverGraph().observe(shape, shapes.shapes, boxes, adjacentBoxCells, xBox, config, result);
}

const ShapeSolver::Assignments &ShapeSolver::assignments(const Structure::Instance &instance, AssignmentPool &pool) {
    if (const int *cached = pool.index.find(instance.shape))
        return pool.list[*cached];
    const Structure::Pool &shapes = pool.shapes;
    const Structure::Shape &shape = shapes.shapes.list.data[instance.shape];
    const ShapeSolverType::Boxes boxes(shapes.instances.boxes.data.data + instance.boxes.offset, (int)instance.boxes.count);
    const int id = pool.list.size;
    pool.list.push_back(ShapeSolverDfs().buildAssignments(shape, shapes.shapes, boxes, pool.storage));
    pool.index.emplace(instance.shape, id);
    return pool.list[id];
}

void ShapeSolver::forEachAssignment(const Structure::Instance &instance, const Structure::Pool &shapes,
                                    const std::function<void(const vector<char> &assignment, long double ways)> &callback) {
    const Structure::Shape &shape = shapes.shapes.list[instance.shape];
    const ShapeSolverType::Boxes boxes(shapes.instances.boxes.data.data + instance.boxes.offset, (int)instance.boxes.count);
    ShapeSolverDfs().forEachAssignment(shape, shapes.shapes, boxes, callback);
}

span<const char> ShapeSolver::sampleAssignment(const AssignmentPool &pool, const Assignments &assignments, int componentMines, long double unit) {
    const ShapeSolverDfs::AssignmentStorage &storage = pool.storage;
    const ShapeSolverDfs::Assignment *entries = storage.entries.data.data + assignments.entries.offset;
    const int *order = storage.order.data.data + assignments.order.offset;
    const int *groupStart = storage.groupStart.data.data + assignments.groupStart.offset;
    const long double total = storage.ways.data.data[assignments.ways.offset + componentMines];
    const long double threshold = unit * total;
    const int begin = groupStart[componentMines];
    const int end = groupStart[componentMines + 1];
    int low = begin;
    int high = end;
    while (low < high) {
        const int middle = low + (high - low) / 2;
        if (entries[order[middle]].cumulative <= threshold)
            low = middle + 1;
        else
            high = middle;
    }
    assert_(low < end, "ShapeSolver::sampleAssignment: 抽样未命中 Box 雷数赋值");
    const ShapeSolverDfs::Assignment &chosen = entries[order[low]];
    return span<const char>(storage.boxMines.data.data + assignments.boxMines.offset + chosen.boxMinesOffset, assignments.boxCount);
}

} // 命名空间 mss::probability
