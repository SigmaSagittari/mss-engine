#include "algo/probability_engine/shape_solver/graph_solver/graph_solver.h"

#include <algorithm>
#include <limits>
#include <utility>

#include "algo/probability_engine/shape_solver/graph_solver/graph_step.h"
#include "core/algorithm/combination.h"
#include "core/compiler.h"
#include "core/datastructure/flat_hashtable.h"
#include "core/datastructure/hash.h"

namespace mss::probability {

struct ShapeSolverGraph::Workspace {
    // 每个 frontier 状态的 Count 用 next 串成一条链，存在全局 counts 数组里。
    // 试过按状态单独分配数组和哈希表，链的局部性和零额外分配最快；警告后人不要随手替换。
    struct State {
        int wordOffset;
        int firstCount;
        int lastCount;
    };

    struct Count {
        long double ways;
        int mineCount;
        // 本组矩在 momentValues 里的起点。
        int momentOffset;
        int next;
    };

    // 分布 DP 的一层 frontier；相邻两步在 current/next 之间轮换。
    struct Layer {
        vector<State> states;
        vector<Count> counts;
        vector<Structure::BoxId> momentBoxes;
        vector<long double> momentValues;
        // 每个 frontier slot 用 4 位存 Box 雷数；一个 Box 最多 8 格。
        vector<unsigned long long> frontierWords;
        FlatHashTable<U128, int, U128Hash> index;

        int frontierValue(const State &state, int slot) const;
        void reset();
    };

    struct ObservedCount {
        long double ways;
        int componentMines;
        int neighborMines;
        int next;
    };

    // 观测 DP 的一层 frontier，同一 frontier 下按组件雷数和邻居雷数累计。
    struct ObservedLayer {
        vector<State> states;
        vector<ObservedCount> counts;
        vector<char> frontierValues;
        FlatHashTable<U128, int, U128Hash> index;

        void reset();
        ObservedCount &findOrAddCount(State &state, int componentMines, int neighborMines);
    };

    vector<int> offsets;
    vector<Structure::BoxId> adjacent, order;
    ShapeSolverGraphStep::Sequence sequence;
    Layer current, next;
    // 归一化前的各 Box 加权雷数。
    vector<int> momentSlot;
    vector<long double> moments;
    ObservedLayer observedCurrent, observedNext;
};

MSS_NOINLINE ShapeSolverGraph::Workspace &ShapeSolverGraph::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

int ShapeSolverGraph::Workspace::Layer::frontierValue(const State &state, int slot) const {
    const unsigned long long word = frontierWords.data[state.wordOffset + slot / 16];
    return (int)((word >> ((slot & 15) * 4)) & 0xf);
}

void ShapeSolverGraph::Workspace::Layer::reset() {
    states.resize(0);
    counts.resize(0);
    momentBoxes.resize(0);
    momentValues.resize(0);
    frontierWords.resize(0);
    index.clear();
    states.push_back({0, 0, 0});
    counts.push_back({1.0L, 0, 0, -1});
}

template <typename Layer, typename Step>
void ShapeSolverGraph::advanceDistribution(const Layer &current, const Step &plan, Layer &next) {
    const vector<Workspace::State> &states = current.states;
    const vector<Workspace::Count> &counts = current.counts;
    const vector<Structure::BoxId> &momentBoxes = current.momentBoxes;
    const vector<long double> &momentValues = current.momentValues;

    // 按 StepPlan 限定当前 Box 的雷数；合并相同 frontier 与组件总雷数，并传播已闭合 Box 的加权雷数。
    next.states.resize(0);
    next.counts.resize(0);
    next.momentValues.resize(0);
    next.frontierWords.resize(0);
    next.index.clear();
    next.momentBoxes = momentBoxes;
    for (int i = 0; i < (int)plan.closings.size; ++i)
        next.momentBoxes.push_back(plan.closings[i].box);

    for (int stateIndex = 0; stateIndex < (int)states.size; ++stateIndex) {
        const Workspace::State &state = states.data[stateIndex];
        int minMine = 0;
        int maxMine = plan.boxSize;
        for (int checkIndex = 0; checkIndex < (int)plan.checks.size; ++checkIndex) {
            const ShapeSolverGraphStep::Check &check = plan.checks[checkIndex];
            int partial = 0;
            for (int i = 0; i < check.readCount; ++i)
                partial += current.frontierValue(state, check.readSlots[i]);
            minMine = std::max(minMine, check.sum - partial - check.remainingSize);
            maxMine = std::min(maxMine, check.sum - partial);
        }
        for (int mine = minMine; mine <= maxMine; ++mine) {
            const int packedOffset = (int)next.frontierWords.size;
            for (int slot = 0; slot < (int)plan.gather.size; ++slot) {
                if ((slot & 15) == 0)
                    next.frontierWords.push_back(0);
                const int source = plan.gather[slot];
                const unsigned long long value = source < 0 ? (unsigned long long)mine : (unsigned long long)current.frontierValue(state, source);
                next.frontierWords.data[next.frontierWords.size - 1] |= value << ((slot & 15) * 4);
            }
            U128Hasher hasher;
            for (int i = packedOffset; i < (int)next.frontierWords.size; ++i)
                hasher.mix(next.frontierWords.data[i]);
            const U128 hash = hasher.finalize();
            Workspace::State *target;
            if (const int *found = next.index.find(hash)) {
                next.frontierWords.size = packedOffset;
                target = &next.states.data[*found];
            } else {
                const int id = (int)next.states.size;
                next.states.push_back({packedOffset, -1, -1});
                next.index.emplace(hash, id);
                target = &next.states.data[id];
            }
            const long double factor = Combination().chooseSmall(plan.boxSize, mine);
            const bool factorIsOne = factor == 1.0L;
            for (int sourceIndex = state.firstCount; sourceIndex >= 0; sourceIndex = counts.data[sourceIndex].next) {
                const Workspace::Count &source = counts.data[sourceIndex];
                const int mineCount = source.mineCount + mine;
                int targetIndex = target->firstCount;
                while (targetIndex >= 0 && next.counts.data[targetIndex].mineCount != mineCount)
                    targetIndex = next.counts.data[targetIndex].next;
                const bool firstContribution = targetIndex < 0;
                if (firstContribution) {
                    targetIndex = (int)next.counts.size;
                    next.counts.push_back({0.0L, mineCount, (int)next.momentValues.size, -1});
                    if (target->lastCount >= 0)
                        next.counts.data[target->lastCount].next = targetIndex;
                    else
                        target->firstCount = targetIndex;
                    target->lastCount = targetIndex;
                    next.momentValues.resize(next.momentValues.size + next.momentBoxes.size);
                }
                Workspace::Count &targetCount = next.counts.data[targetIndex];
                const long double ways = factorIsOne ? source.ways : source.ways * factor;
                targetCount.ways += ways;
                for (int slot = 0; slot < (int)momentBoxes.size; ++slot) {
                    const long double contribution = momentValues.data[source.momentOffset + slot] * (factorIsOne ? 1.0L : factor);
                    long double &targetValue = next.momentValues.data[targetCount.momentOffset + slot];
                    targetValue = firstContribution ? contribution : targetValue + contribution;
                }
                for (int i = 0; i < (int)plan.closings.size; ++i) {
                    const ShapeSolverGraphStep::Closing &closing = plan.closings[i];
                    const long double boxMine = closing.oldSlot < 0 ? (long double)mine : (long double)current.frontierValue(state, closing.oldSlot);
                    const long double contribution = boxMine * ways;
                    long double &targetValue = next.momentValues.data[targetCount.momentOffset + momentBoxes.size + i];
                    targetValue = firstContribution ? contribution : targetValue + contribution;
                }
            }
        }
    }
}

void ShapeSolverGraph::Workspace::ObservedLayer::reset() {
    states.resize(0);
    counts.resize(0);
    frontierValues.resize(0);
    index.clear();
    states.push_back({0, 0, 0});
    counts.push_back({1.0L, 0, 0, -1});
}

ShapeSolverGraph::Workspace::ObservedCount &ShapeSolverGraph::Workspace::ObservedLayer::findOrAddCount(State &state, int componentMines, int neighborMines) {
    for (int index = state.firstCount; index >= 0; index = counts.data[index].next)
        if (counts.data[index].componentMines == componentMines && counts.data[index].neighborMines == neighborMines)
            return counts.data[index];
    const int index = (int)counts.size;
    counts.push_back({0.0L, componentMines, neighborMines, -1});
    if (state.lastCount >= 0)
        counts.data[state.lastCount].next = index;
    else
        state.firstCount = index;
    state.lastCount = index;
    return counts.data[index];
}

template <typename Layer, typename Step>
void ShapeSolverGraph::advanceObservation(const Layer &current, const Step &plan, Layer &next, int adjacent, Structure::BoxId xBox) {
    const vector<Workspace::State> &states = current.states;
    const vector<Workspace::ObservedCount> &counts = current.counts;
    const vector<char> &frontierValues = current.frontierValues;

    // 推进同一 frontier 转移，同时把当前 Box 的雷分到点击格邻居和其余格中。
    next.states.resize(0);
    next.counts.resize(0);
    next.frontierValues.resize(0);
    next.index.clear();
    const bool isXBox = plan.box == xBox;
    const int size = plan.boxSize;
    const int pool = isXBox ? size - 1 : size;
    for (int stateIndex = 0; stateIndex < (int)states.size; ++stateIndex) {
        const Workspace::State &state = states.data[stateIndex];
        int minMine = 0;
        int maxMine = plan.boxSize;
        for (int checkIndex = 0; checkIndex < (int)plan.checks.size; ++checkIndex) {
            const ShapeSolverGraphStep::Check &check = plan.checks[checkIndex];
            int partial = 0;
            for (int i = 0; i < check.readCount; ++i)
                partial += frontierValues.data[state.wordOffset + check.readSlots[i]];
            minMine = std::max(minMine, check.sum - partial - check.remainingSize);
            maxMine = std::min(maxMine, check.sum - partial);
        }
        for (int mine = minMine; mine <= maxMine; ++mine) {
            U128Hasher hasher;
            for (int slot = 0; slot < (int)plan.gather.size; ++slot) {
                const int source = plan.gather[slot];
                const char value = source < 0 ? (char)mine : frontierValues.data[state.wordOffset + source];
                hasher.mix((unsigned long long)(unsigned char)value);
            }
            const U128 hash = hasher.finalize();
            Workspace::State *target;
            if (const int *found = next.index.find(hash)) {
                target = &next.states.data[*found];
            } else {
                const int id = (int)next.states.size;
                next.states.push_back({(int)next.frontierValues.size, -1, -1});
                for (int slot = 0; slot < (int)plan.gather.size; ++slot) {
                    const int source = plan.gather[slot];
                    const char value = source < 0 ? (char)mine : frontierValues.data[state.wordOffset + source];
                    next.frontierValues.push_back(value);
                }
                next.index.emplace(hash, id);
                target = &next.states.data[id];
            }
            if (!isXBox && adjacent == 0) {
                const long double factor = Combination().chooseSmall(size, mine);
                for (int sourceIndex = state.firstCount; sourceIndex >= 0; sourceIndex = counts.data[sourceIndex].next) {
                    const Workspace::ObservedCount &source = counts.data[sourceIndex];
                    Workspace::ObservedCount &destination = next.findOrAddCount(*target, source.componentMines + mine, source.neighborMines);
                    destination.ways += source.ways * factor;
                }
                continue;
            }
            const int maxAdjacent = std::min(adjacent, mine);
            for (int neighborMines = 0; neighborMines <= maxAdjacent; ++neighborMines) {
                const int remaining = mine - neighborMines;
                if (remaining > pool - adjacent)
                    continue;
                const long double factor = Combination().chooseSmall(adjacent, neighborMines) * Combination().chooseSmall(pool - adjacent, remaining);
                for (int sourceIndex = state.firstCount; sourceIndex >= 0; sourceIndex = counts.data[sourceIndex].next) {
                    const Workspace::ObservedCount &source = counts.data[sourceIndex];
                    Workspace::ObservedCount &destination = next.findOrAddCount(*target, source.componentMines + mine, source.neighborMines + neighborMines);
                    destination.ways += source.ways * factor;
                }
            }
        }
    }
}

ShapeSolverType::Distribution ShapeSolverGraph::analyze(const Structure::Shape &shape, const Structure::Pool::Shapes &shapes, ShapeSolverType::Boxes boxes, const ShapeSolverConfig &config, vectorPool<long double> &values) {
    Workspace &workspace = getWorkspace();
    const int boxCount = boxes.size;
    vector<int> &offsets = workspace.offsets;
    vector<Structure::BoxId> &adjacent = workspace.adjacent;
    vector<Structure::BoxId> &order = workspace.order;
    ShapeSolverGraphStep().buildAdjacency(shape, shapes, boxCount, offsets, adjacent);
    ShapeSolverGraphStep().makeOrder(offsets, adjacent, config, order);

    Workspace::Layer &initial = workspace.current;
    Workspace::Layer &alternate = workspace.next;
    Workspace::Layer *current = &initial;
    Workspace::Layer *next = &alternate;
    current->reset();
    next->reset();
    ShapeSolverGraphStep::Sequence &sequence = workspace.sequence;
    ShapeSolverGraphStep().prepareSteps(shape, shapes, order, sequence);
    for (int step = 0; step < (int)order.size; ++step) {
        const ShapeSolverGraphStep::StepPlan plan = ShapeSolverGraphStep().makeStep(shape, shapes, boxes, order, step, sequence);
        advanceDistribution(*current, plan, *next);
        std::swap(current, next);
    }
    ShapeSolverType::Distribution result;
    result.boxCount = boxCount;
    result.tCount = 0;
    if (current->states.size == 0) {
        result.ways = {0, 0};
        result.expectations = {0, 0};
        result.start = 0;
        return result;
    }
    int start = std::numeric_limits<int>::max();
    int end = -1;
    for (int stateIndex = 0; stateIndex < (int)current->states.size; ++stateIndex) {
        const Workspace::State &layerState = current->states.data[stateIndex];
        for (int index = layerState.firstCount; index >= 0; index = current->counts.data[index].next) {
            start = std::min(start, current->counts.data[index].mineCount);
            end = std::max(end, current->counts.data[index].mineCount);
        }
    }

    const int distributionSize = end - start + 1;
    vector<int> &momentSlot = workspace.momentSlot;
    momentSlot.resize(boxCount);
    std::fill(momentSlot.data, momentSlot.data + boxCount, -1);
    for (int slot = 0; slot < (int)current->momentBoxes.size; ++slot)
        momentSlot.data[current->momentBoxes.data[slot]] = slot;
    result.ways = values.push_back();
    for (int i = 0; i < distributionSize; ++i)
        values.push_back(result.ways, 0.0L);
    vector<long double> &moments = workspace.moments;
    moments.resize((long long)distributionSize * boxCount);
    std::fill(moments.data, moments.data + moments.size, 0.0L);
    for (int stateIndex = 0; stateIndex < (int)current->states.size; ++stateIndex) {
        const Workspace::State &layerState = current->states.data[stateIndex];
        for (int index = layerState.firstCount; index >= 0; index = current->counts.data[index].next) {
            const Workspace::Count &count = current->counts.data[index];
            const int mineIndex = count.mineCount - start;
            values.data.data[result.ways.offset + mineIndex] += count.ways;
            long double *row = moments.data + (long long)mineIndex * boxCount;
            const long double *frontierMoments = current->momentValues.data + count.momentOffset;
            for (int box = 0; box < boxCount; ++box)
                row[box] += frontierMoments[momentSlot[box]];
        }
    }
    result.expectations = values.push_back();
    for (int mineIndex = 0; mineIndex < distributionSize; ++mineIndex) {
        const long double weight = values.data.data[result.ways.offset + mineIndex];
        const long double *row = moments.data + (long long)mineIndex * boxCount;
        for (int box = 0; box < boxCount; ++box)
            values.push_back(result.expectations, weight == 0.0L ? 0.0L : row[box] / weight);
    }
    result.start = start;
    return result;
}

void ShapeSolverGraph::observe(const Structure::Shape &shape, const Structure::Pool::Shapes &shapes, ShapeSolverType::Boxes boxes, const vector<int> &adjacentBoxCells, Structure::BoxId xBox, const ShapeSolverConfig &config, ShapeSolverType::Observed &result) {
    Workspace &workspace = getWorkspace();
    vector<int> &offsets = workspace.offsets;
    vector<Structure::BoxId> &adjacent = workspace.adjacent;
    vector<Structure::BoxId> &order = workspace.order;
    ShapeSolverGraphStep().buildAdjacency(shape, shapes, boxes.size, offsets, adjacent);
    ShapeSolverGraphStep().makeOrder(offsets, adjacent, config, order);

    result.values.data.resize(0);
    Workspace::ObservedLayer &initial = workspace.observedCurrent;
    Workspace::ObservedLayer &alternate = workspace.observedNext;
    Workspace::ObservedLayer *current = &initial;
    Workspace::ObservedLayer *next = &alternate;
    current->reset();
    next->reset();
    ShapeSolverGraphStep::Sequence &sequence = workspace.sequence;
    ShapeSolverGraphStep().prepareSteps(shape, shapes, order, sequence);
    for (int step = 0; step < (int)order.size; ++step) {
        const ShapeSolverGraphStep::StepPlan plan = ShapeSolverGraphStep().makeStep(shape, shapes, boxes, order, step, sequence);
        advanceObservation(*current, plan, *next, adjacentBoxCells[plan.box], xBox);
        std::swap(current, next);
    }
    int starts[9];
    int ends[9];
    for (int neighborMines = 0; neighborMines <= 8; ++neighborMines) {
        starts[neighborMines] = std::numeric_limits<int>::max();
        ends[neighborMines] = -1;
    }
    for (int stateIndex = 0; stateIndex < (int)current->states.size; ++stateIndex) {
        const Workspace::State &layerState = current->states.data[stateIndex];
        for (int index = layerState.firstCount; index >= 0; index = current->counts.data[index].next) {
            const Workspace::ObservedCount &count = current->counts.data[index];
            starts[count.neighborMines] = std::min(starts[count.neighborMines], count.componentMines);
            ends[count.neighborMines] = std::max(ends[count.neighborMines], count.componentMines);
        }
    }
    for (int neighborMines = 0; neighborMines <= 8; ++neighborMines) {
        result.start[neighborMines] = ends[neighborMines] < 0 ? 0 : starts[neighborMines];
        result.ways[neighborMines] = result.values.push_back();
        for (int mine = starts[neighborMines]; mine <= ends[neighborMines]; ++mine)
            result.values.push_back(result.ways[neighborMines], 0.0L);
    }
    for (int stateIndex = 0; stateIndex < (int)current->states.size; ++stateIndex) {
        const Workspace::State &layerState = current->states.data[stateIndex];
        for (int index = layerState.firstCount; index >= 0; index = current->counts.data[index].next) {
            const Workspace::ObservedCount &count = current->counts.data[index];
            result.values.data.data[result.ways[count.neighborMines].offset + count.componentMines - result.start[count.neighborMines]] += count.ways;
        }
    }
}

} // 命名空间 mss::probability
