#include "algo/probability_engine/shape_solver/graph_solver/graph_solver.h"

#include <algorithm>
#include <limits>

#include "algo/probability_engine/shape_solver/graph_solver/graph_step.h"
#include "core/algorithm/combination.h"
#include "core/assert.h"
#include "core/compiler.h"

namespace mss::probability {

struct ShapeSolverGraph::Workspace {
    struct Row {
        int first, last; // 雷数闭区间。last < 0 表示没有可行路径。
        mss::size_t offset;

        void include(const Row &source, int mines) {
            first = std::min(first, source.first + mines);
            last = std::max(last, source.last + mines);
        }
    };
    struct Polynomials {
        vector<Row> rows;
        vector<long double> ways;

        void clear() {
            rows.clear();
            ways.clear();
        }
        void append(mss::size_t states) {
            const mss::size_t begin = rows.size;
            rows.resize(begin + states);
            std::fill(rows.data + begin, rows.data + rows.size, Row{std::numeric_limits<int>::max(), -1, 0});
        }
        // 先合并所有入边的雷数范围，再连续分配本层系数，区间内不可达的档位保留零。
        void allocate(mss::size_t begin) {
            mss::size_t end = ways.size;
            for (mss::size_t i = begin; i < rows.size; ++i) {
                Row &row = rows[i];
                row.offset = end;
                if (row.last >= 0) end += row.last - row.first + 1;
            }
            const mss::size_t start = ways.size;
            ways.resize(end);
            std::fill(ways.data + start, ways.data + end, 0.0L);
        }
    };
    struct Graph {
        struct Layer {
            mss::size_t firstRow, firstEdge;
        };
        vector<Layer> layers;
        vector<ShapeSolverGraphStep::Edge> edges;
        Polynomials prefix, rolling[2]; // 反向计数与观测分时复用两层缓冲。
    };

    vector<Structure::BoxId> order;
    Graph graph;
};

MSS_NOINLINE ShapeSolverGraph::Workspace &ShapeSolverGraph::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

template <bool Cancellable, typename Graph>
bool ShapeSolverGraph::propagatePrefixes(Graph &graph, int step, int boxSize, int states, Cancellation *task) {
    Workspace::Polynomials &prefix = graph.prefix;
    const Workspace::Graph::Layer layer = graph.layers[step];
    const mss::size_t begin = prefix.rows.size;
    prefix.append(states);
    const Workspace::Row *source = prefix.rows.data + layer.firstRow;
    Workspace::Row *target = prefix.rows.data + begin;
    for (mss::size_t i = layer.firstEdge; i < graph.edges.size; ++i) {
        if constexpr (Cancellable)
            if (!(i & 1023) && !task->running()) return false;
        const ShapeSolverGraphStep::Edge &edge = graph.edges[i];
        target[edge.to].include(source[edge.from], edge.mines);
    }
    prefix.allocate(begin);
    for (mss::size_t i = layer.firstEdge; i < graph.edges.size; ++i) {
        if constexpr (Cancellable)
            if (!(i & 1023) && !task->running()) return false;
        const ShapeSolverGraphStep::Edge &edge = graph.edges[i];
        const Workspace::Row &from = source[edge.from];
        const Workspace::Row &to = target[edge.to];
        const long double weight = Combination().chooseSmall(boxSize, edge.mines);
        long double *dest = prefix.ways.data + to.offset + (from.first + edge.mines - to.first);
        for (int j = 0; j <= from.last - from.first; ++j)
            dest[j] += prefix.ways[from.offset + j] * weight;
    }
    graph.layers.push_back({begin, graph.edges.size});
    return true;
}

template <bool Cancellable, typename Graph>
bool ShapeSolverGraph::accumulateExpectations(Graph &graph, ShapeSolverType::Boxes boxes, const vector<Structure::BoxId> &order, long double *moments, Cancellation *task) {
    const Workspace::Polynomials &prefix = graph.prefix;
    const Workspace::Row &total = prefix.rows[graph.layers[boxes.size].firstRow];
    Workspace::Polynomials &end = graph.rolling[boxes.size & 1];
    end.clear();
    end.rows.push_back({0, 0, 0});
    end.ways.push_back(1.0L);

    // 每条完整路径在当前 Box 恰好经过一条边。前后缀按雷数卷积，直接累计该 Box 的加权雷数。
    for (int step = boxes.size - 1; step > 0; --step) {
        const Structure::BoxId box = order[step];
        const int size = (int)boxes[box].count;
        const Workspace::Graph::Layer layer = graph.layers[step];
        const Workspace::Graph::Layer next = graph.layers[step + 1];
        const Workspace::Polynomials &right = graph.rolling[(step + 1) & 1];
        Workspace::Polynomials &left = graph.rolling[step & 1];
        left.clear();
        left.append((int)(next.firstRow - layer.firstRow));
        for (mss::size_t i = layer.firstEdge; i < next.firstEdge; ++i) {
            if constexpr (Cancellable)
                if (!(i & 1023) && !task->running()) return false;
            const ShapeSolverGraphStep::Edge &edge = graph.edges[i];
            const Workspace::Row &tail = right.rows[edge.to];
            if (tail.last >= 0) left.rows[edge.from].include(tail, edge.mines);
        }
        left.allocate(0);
        for (mss::size_t i = layer.firstEdge; i < next.firstEdge; ++i) {
            if constexpr (Cancellable)
                if (!(i & 1023) && !task->running()) return false;
            const ShapeSolverGraphStep::Edge &edge = graph.edges[i];
            const Workspace::Row &tail = right.rows[edge.to];
            if (tail.last < 0) continue;
            const Workspace::Row &row = left.rows[edge.from];
            const Workspace::Row &head = prefix.rows[layer.firstRow + edge.from];
            const long double weight = Combination().chooseSmall(size, edge.mines);
            long double *dest = left.ways.data + row.offset + (tail.first + edge.mines - row.first);
            const int first = head.first + edge.mines + tail.first - total.first;
            for (int j = 0; j <= tail.last - tail.first; ++j) {
                const long double ways = right.ways[tail.offset + j] * weight;
                dest[j] += ways;
                if (!edge.mines) continue;
                const long double contribution = ways * edge.mines;
                for (int k = 0; k <= head.last - head.first; ++k)
                    moments[(mss::size_t)(first + j + k) * boxes.size + box] += prefix.ways[head.offset + k] * contribution;
            }
        }
    }
    // 第一个 Box 之前只有空前缀。直接累加其期望，不再构造无人读取的根后缀。
    const Structure::BoxId firstBox = order[0];
    const Workspace::Polynomials &right = graph.rolling[1];
    for (mss::size_t i = 0; i < graph.layers[1].firstEdge; ++i) {
        const ShapeSolverGraphStep::Edge &edge = graph.edges[i];
        const Workspace::Row &tail = right.rows[edge.to];
        if (!edge.mines || tail.last < 0) continue;
        const long double weight = Combination().chooseSmall((int)boxes[firstBox].count, edge.mines);
        const int first = edge.mines + tail.first - total.first;
        for (int j = 0; j <= tail.last - tail.first; ++j)
            moments[(mss::size_t)(first + j) * boxes.size + firstBox] += right.ways[tail.offset + j] * weight * edge.mines;
    }
    for (int i = 0; i <= total.last - total.first; ++i) {
        const long double ways = prefix.ways[total.offset + i];
        if (ways == 0.0L) continue;
        long double *row = moments + (mss::size_t)i * boxes.size;
        for (int box = 0; box < boxes.size; ++box) row[box] /= ways;
    }
    return true;
}

ShapeSolverType::Distribution ShapeSolverGraph::analyze(const Structure::Instance &instance, const Structure::Pool &pool, vectorPool<long double> &values) {
    Workspace &workspace = getWorkspace();
    vector<Structure::BoxId> &order = workspace.order;
    Workspace::Graph &graph = workspace.graph;
    const ShapeSolverType::Boxes boxes = pool.instances.boxesOf(instance);
    ShapeSolverGraphStep steps;
    ShapeSolverGraphStep::Sequence &sequence = steps.prepareSteps(pool.shapes.list[instance.shape], pool, boxes, order);
    int states = 1;
    graph.edges.clear();
    graph.layers.clear();
    graph.layers.push_back({0, 0});
    graph.prefix.clear();
    graph.prefix.rows.push_back({0, 0, 0});
    graph.prefix.ways.push_back(1.0L);
    return Cancellation::Check().dispatch([&]<bool Cancellable>(Cancellation *task) -> ShapeSolverType::Distribution {
        for (int step = 0; step < boxes.size; ++step) {
            const Structure::BoxId box = order[step];
            const int size = (int)boxes[box].count;
            states = steps.makeStep<Cancellable>(sequence, box, size, size, graph.edges, task);
            if (!states || !propagatePrefixes<Cancellable>(graph, step, size, states, task))
                return {{0, 0}, {0, 0}, 0, boxes.size, 0};
        }
        assert_(states == 1, "图求解结束时仍有未合并的状态");
        const Workspace::Row &total = graph.prefix.rows[graph.layers[boxes.size].firstRow];
        const int count = total.last - total.first + 1;
        vectorPool<long double>::vector ways = values.push_back();
        for (int i = 0; i < count; ++i) values.push_back(ways, graph.prefix.ways[total.offset + i]);
        vectorPool<long double>::vector expectations = values.push_back();
        expectations.count = (mss::size_t)count * boxes.size;
        values.data.resize(values.data.size + expectations.count);
        long double *moments = values.span(expectations).begin();
        std::fill(moments, moments + expectations.count, 0.0L);
        if (!accumulateExpectations<Cancellable>(graph, boxes, order, moments, task)) {
            values.pop_back(ways);
            return {};
        }
        return {ways, expectations, total.first, boxes.size, 0};
    });
}

void ShapeSolverGraph::observe(const Structure::Instance &instance, const Structure::Pool &pool, const vector<int> &adjacentBoxCells, Structure::BoxId xBox, ShapeSolverType::Observed &result) {
    Workspace &workspace = getWorkspace();
    vector<Structure::BoxId> &order = workspace.order;
    Workspace::Graph &graph = workspace.graph;
    const ShapeSolverType::Boxes boxes = pool.instances.boxesOf(instance);
    ShapeSolverGraphStep steps;
    ShapeSolverGraphStep::Sequence &sequence = steps.prepareSteps(pool.shapes.list[instance.shape], pool, boxes, order);
    int states = 1;
    // 观测只需要本步的边，按分量雷数和邻居雷数滚动计数。
    vector<ShapeSolverGraphStep::Edge> &edges = graph.edges;
    Workspace::Polynomials *arrays = graph.rolling;
    int stride = 1;
    arrays[0].clear();
    arrays[0].rows.push_back({0, 0, 0});
    arrays[0].ways.push_back(1.0L);
    Cancellation::Check().dispatch([&]<bool Cancellable>(Cancellation *task) {
        for (int step = 0; step < boxes.size; ++step) {
            const Structure::BoxId box = order[step];
            const int size = (int)boxes[box].count;
            const int adjacent = adjacentBoxCells[box];
            const int maxMines = size - (box == xBox);
            const int other = maxMines - adjacent;
            edges.clear();
            states = steps.makeStep<Cancellable>(sequence, box, size, maxMines, edges, task);
            if (!states) {
                result.values.data.clear();
                for (int i = 0; i < 9; ++i) {
                    result.start[i] = 0;
                    result.ways[i] = result.values.push_back();
                }
                return;
            }
            const Workspace::Polynomials &current = arrays[step & 1];
            Workspace::Polynomials &next = arrays[(step + 1) & 1];
            const int newStride = stride + adjacent;
            next.clear();
            // 目标状态按首次出现编号。边数等于状态数时，第 i 条边是状态 i 唯一的入边。
            // 当前 Box 不含邻格时，各行只平移雷数区间，可直接写入整段计数。
            if (!adjacent && edges.size == states) {
                // 危险：下方逐行写入区间和偏移，空行也要更新偏移。
                next.rows.resize((mss::size_t)states * stride);
                mss::size_t count = 0;
                for (int i = 0; i < states; ++i) {
                    if constexpr (Cancellable)
                        if (!(i & 1023) && !task->running()) return;
                    const ShapeSolverGraphStep::Edge &edge = edges[i];
                    const Workspace::Row *src = current.rows.data + (mss::size_t)edge.from * stride;
                    Workspace::Row *dst = next.rows.data + (mss::size_t)i * stride;
                    for (int k = 0; k < stride; ++k) {
                        dst[k] = src[k];
                        dst[k].offset = count;
                        if (src[k].last < 0) continue;
                        dst[k].first += edge.mines;
                        dst[k].last += edge.mines;
                        count += src[k].last - src[k].first + 1;
                    }
                }
                // 危险：每个状态独占一段，下面的赋值覆盖全部系数。
                next.ways.resize(count);
                for (int i = 0; i < states; ++i) {
                    if constexpr (Cancellable)
                        if (!(i & 1023) && !task->running()) return;
                    const ShapeSolverGraphStep::Edge &edge = edges[i];
                    const long double weight = Combination().chooseSmall(maxMines, edge.mines);
                    const mss::size_t from = current.rows[(mss::size_t)edge.from * stride].offset;
                    const mss::size_t to = next.rows[(mss::size_t)i * stride].offset;
                    const mss::size_t end = i + 1 < states ? next.rows[(mss::size_t)(i + 1) * stride].offset : count;
                    for (mss::size_t j = 0; j < end - to; ++j)
                        next.ways[to + j] = current.ways[from + j] * weight;
                }
                continue;
            }
            next.append((mss::size_t)states * newStride);
            for (mss::size_t i = 0; i < edges.size; ++i) {
                if constexpr (Cancellable)
                    if (!(i & 1023) && !task->running()) return;
                const ShapeSolverGraphStep::Edge &edge = edges[i];
                const int lo = std::max(0, edge.mines - other);
                const int hi = std::min(adjacent, edge.mines);
                const Workspace::Row *src = current.rows.data + (mss::size_t)edge.from * stride;
                Workspace::Row *dst = next.rows.data + (mss::size_t)edge.to * newStride;
                for (int k = 0; k < stride; ++k) {
                    if (src[k].last < 0) continue;
                    for (int nb = lo; nb <= hi; ++nb) dst[k + nb].include(src[k], edge.mines);
                }
            }
            next.allocate(0);
            for (mss::size_t i = 0; i < edges.size; ++i) {
                if constexpr (Cancellable)
                    if (!(i & 1023) && !task->running()) return;
                const ShapeSolverGraphStep::Edge &edge = edges[i];
                const int lo = std::max(0, edge.mines - other);
                const int hi = std::min(adjacent, edge.mines);
                const Workspace::Row *src = current.rows.data + (mss::size_t)edge.from * stride;
                const Workspace::Row *dst = next.rows.data + (mss::size_t)edge.to * newStride;
                for (int nb = lo; nb <= hi; ++nb) {
                    const long double weight = Combination().chooseSmall(adjacent, nb) * Combination().chooseSmall(other, edge.mines - nb);
                    for (int k = 0; k < stride; ++k) {
                        const Workspace::Row &from = src[k];
                        if (from.last < 0) continue;
                        const Workspace::Row &to = dst[k + nb];
                        long double *target = next.ways.data + to.offset + (from.first + edge.mines - to.first);
                        for (int j = 0; j <= from.last - from.first; ++j)
                            target[j] += current.ways[from.offset + j] * weight;
                    }
                }
            }
            stride = newStride;
        }
        assert_(states == 1, "图观测结束时仍有未合并的状态");
        result.values.data.clear();
        const Workspace::Polynomials &last = arrays[boxes.size & 1];
        for (int i = 0; i < 9; ++i) {
            result.start[i] = 0;
            result.ways[i] = result.values.push_back();
            if (i >= stride || last.rows[i].last < 0) continue;
            const Workspace::Row &row = last.rows[i];
            result.start[i] = row.first;
            for (int j = 0; j <= row.last - row.first; ++j)
                result.values.push_back(result.ways[i], last.ways[row.offset + j]);
        }
    });
}

} // 命名空间 mss::probability
