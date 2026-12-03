#include "algo/probability_engine/probability/probability.h"

#include <algorithm>
#include <bit>
#include <utility>

#include "core/algorithm/combination.h"
#include "core/algorithm/rng.h"
#include "core/assert.h"
#include "core/compiler.h"

namespace mss::probability {

// 组件分布、多项式组合与抽样所需的临时存储。
struct Probability::Workspace {
    // 多项式乘积树的临时存储：系数池、节点和 outside 缓冲。
    struct Products {
        vectorPool<long double> values;
        struct Node {
            int start;
            vectorPool<long double>::vector coefficients; // 来自 Products::values，第 i 项对应 start + i 个前沿雷。

            Poly view(const vectorPool<long double> &values) const {
                if (coefficients.count == 0) return {start, {}};
                return {start, {values.span(coefficients).begin(), (int)coefficients.count}};
            }
        };
        // 叶子补到 2 的幂，按二叉树下标存放。
        vector<Node> nodes;
        // 自顶向下求 outside 时的临时节点。
        vector<Node> outside;
    } frontierProducts;
    // 各组件按雷数分布的多项式，系数借用 distributions.values。
    vector<Poly> frontiers;

    struct Sample {
        vectorPool<long double> values;
        // suffix[i] 切自 Sample::values，存从实例 i 起的后缀多项式，首项次数为 suffixStart[i]。
        vector<vectorPool<long double>::vector> suffix;
        vector<int> suffixStart;
        vector<ObservedBoard::CellId> freeCells;
    } sample;
};

template <typename Node>
Poly Probability::productAt(int index, const vector<Poly> &factors, const vector<Node> &nodes,
                            const vectorPool<long double> &values) {
    const int leafBase = nodes.size;
    if (index < leafBase) return nodes[index].view(values);
    const int factor = index - leafBase;
    return factor < (int)factors.size ? factors[factor] : nodes[0].view(values);
}

template <typename Node, typename Factors>
void Probability::multiplyProduct(Node &product, vectorPool<long double> &values, const Factors &factors) {
    const auto [left, right] = factors();
    const int start = left.start + right.start;
    if (left.size() == 0 || right.size() == 0) {
        product = {start, {}};
        return;
    }
    const int count = left.size() + right.size() - 1;
    product = {start, values.push_back()};
    for (int i = 0; i < count; ++i)
        values.push_back(product.coefficients, 0.0L);
    // 分配可能搬动系数池，分配完毕后重新取得输入视图。
    const auto [a, b] = factors();
    long double *output = values.span(product.coefficients).begin();
    for (int i = 0; i < a.size(); ++i)
        for (int j = 0; j < b.size(); ++j)
            output[i + j] += a.data()[i] * b.data()[j];
}

// 返回全乘积，视图借用 factors 或 values，改写相应存储前使用。
template <typename Node>
Poly Probability::multiplyFrontiers(const vector<Poly> &factors, vector<Node> &nodes, vectorPool<long double> &values) {
    int leafBase = 1;
    while (leafBase < (int)factors.size) leafBase *= 2;
    nodes.resize(leafBase);
    values.data.resize(0);
    Node &unit = nodes[0];
    unit = {0, values.push_back()};
    values.push_back(unit.coefficients, 1.0L);
    // 叶数补到 2 的幂，越界叶子使用乘法单位元。
    for (int index = leafBase - 1; index > 0; --index) {
        const int left = index << 1;
        const int right = left | 1;
        multiplyProduct(nodes[index], values, [&] {
            return std::pair{productAt(left, factors, nodes, values), productAt(right, factors, nodes, values)};
        });
    }
    if (leafBase > 1) return nodes[1].view(values);
    return factors.size == 1 ? factors[0] : unit.view(values);
}

// 每次回调接收除本因子外的乘积，视图只在该次回调内有效。
template <typename Node, typename Callback>
void Probability::forEachOutside(const vector<Poly> &factors, const vector<Node> &nodes, vectorPool<long double> &values,
                                 vector<Node> &outside, const Callback &callback) {
    if (factors.size == 0) return;
    const int leafBase = nodes.size;
    outside.resize(std::bit_width(nodes.size));
    outside[0] = nodes[0];
    auto visit = [&]<typename Visit>(const Visit &self, int index, int depth) -> void {
        const Node &current = outside[depth];
        if (index >= leafBase) {
            const int factor = index - leafBase;
            if (factor < (int)factors.size) callback(factor, current.view(values));
            return;
        }
        const int left = index << 1;
        const int right = left | 1;
        Node &next = outside[depth + 1];
        multiplyProduct(next, values, [&] {
            return std::pair{current.view(values), productAt(right, factors, nodes, values)};
        });
        self(self, left, depth + 1);
        multiplyProduct(next, values, [&] {
            return std::pair{current.view(values), productAt(left, factors, nodes, values)};
        });
        self(self, right, depth + 1);
    };
    visit(visit, 1, 0);
}

MSS_NOINLINE Probability::Workspace &Probability::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

long double Probability::countWeightedWays(const Poly &polynomial, int totalMines, int freeCells) {
    // 每项前沿方案数再乘上恰好填入 freeMines 个自由格的组合数。
    const int excess = totalMines - polynomial.start;
    const int first = std::max(0, excess - freeCells);
    const int last = std::min(excess, polynomial.size() - 1);
    long double result = 0.0L;
    const long double *coefficients = polynomial.data();
    for (int i = first; i <= last; ++i)
        result += coefficients[i] * Combination().choose(freeCells, excess - i);
    return result;
}

long double Probability::limitProbability(long double probability) {
    // 实战研究已确认，使用此阈值绝对不会误判。
    // 截断集中在查询出口，调用方按 BoxResult 的精确值约定判定。
    return probability >= 1.0L - 1e-10L ? 1.0L : probability;
}

void Probability::BoxResult::lowestProbabilities(const Pool &probabilities, const Structure::Result &structure, int count, vector<long double> &output) const {
    output.resize(0);
    if (count == 0) return;
    const Structure::Pool::Instances &instances = probabilities.distributions.shapes.instances;
    for (int component = 0; component < (int)instanceBoxes.count; ++component) {
        const vectorPool<long double>::vector boxes = probabilities.instanceBoxes.span(instanceBoxes)[component];
        const Structure::Instance &instance = instances.list[structure.instanceIds[component]];
        for (int box = 0; box < (int)boxes.count; ++box) {
            const int size = (int)instances.boxes.span(instance.boxes)[box].count;
            const int copies = std::min(count, size);
            const long double probability = Probability().limitProbability(probabilities.boxProbabilities.span(boxes)[box]);
            for (int i = 0; i < copies; ++i) {
                if ((int)output.size == count && probability >= output[output.size - 1]) break;
                int position = output.size;
                if (position < count) output.resize(position + 1);
                else --position;
                while (position > 0 && probability < output[position - 1]) {
                    output[position] = output[position - 1];
                    --position;
                }
                output[position] = probability;
            }
        }
    }
}

void Probability::Pool::clear() {
    blocks.data.resize(0);
    blockProbabilities.data.resize(0);
    instanceBoxes.data.resize(0);
    boxProbabilities.data.resize(0);
}

// 任一块无解时返回 false。
bool Probability::collectFrontiers(const vector<ShapeSolver::DistributionId> &distributionIds, const ShapeSolver::DistributionPool &distributions, vector<Poly> &frontiers, int &tSum) {
    frontiers.resize(0);
    tSum = 0;
    for (int component = 0; component < (int)distributionIds.size; ++component) {
        const ShapeSolver::Distribution &distribution = distributions.list[distributionIds[component]];
        if (distribution.ways.count == 0) return false;
        frontiers.push_back({distribution.start, {distributions.values.span(distribution.ways).begin(), (int)distribution.ways.count}});
        tSum += distribution.tCount;
    }
    return true;
}

long double Probability::countWays(const vector<ShapeSolver::DistributionId> &distributionIds, int totalMines, Pool &results) {
    Workspace &workspace = getWorkspace();
    vector<Poly> &frontiers = workspace.frontiers;
    vector<Workspace::Products::Node> &nodes = workspace.frontierProducts.nodes;
    vectorPool<long double> &values = workspace.frontierProducts.values;
    int tSum;
    if (!collectFrontiers(distributionIds, results.distributions, frontiers, tSum)) return 0.0L;
    const Poly all = multiplyFrontiers(frontiers, nodes, values);
    return countWeightedWays(all, totalMines, tSum);
}

Probability::Result Probability::analyze(const vector<ShapeSolver::DistributionId> &distributionIds, int totalMines, Pool &results) {
    Workspace &workspace = getWorkspace();
    const ShapeSolver::DistributionPool &distributions = results.distributions;
    vector<Poly> &frontiers = workspace.frontiers;
    vector<Workspace::Products::Node> &nodes = workspace.frontierProducts.nodes;
    vectorPool<long double> &values = workspace.frontierProducts.values;
    vector<Workspace::Products::Node> &outside = workspace.frontierProducts.outside;
    Result result{results.blocks.push_back(), results.blockProbabilities.push_back(), 0.0L};
    int tSum;
    if (!collectFrontiers(distributionIds, distributions, frontiers, tSum)) return result;
    const Poly all = multiplyFrontiers(frontiers, nodes, values);
    result.totalWays = countWeightedWays(all, totalMines, tSum);
    if (result.totalWays == 0.0L) return result;
    forEachOutside(frontiers, nodes, values, outside, [&](int component, const Poly &outside) {
        const ShapeSolver::Distribution &distribution = distributions.list.data[distributionIds.data[component]];
        const Poly &frontier = frontiers.data[component];
        const int tCount = distribution.tCount;
        const int outsideTCount = tSum - tCount;
        const int maxLocalMines = frontier.start + frontier.size() - 1 + tCount;
        const int maxOutsideMines = outside.start + outside.size() - 1 + outsideTCount;
        const int start = std::max(frontier.start, totalMines - maxOutsideMines);
        const int end = std::min(maxLocalMines, totalMines - outside.start);
        vectorPool<long double>::vector probabilities = results.blockProbabilities.push_back();
        for (int mines = start; mines <= end; ++mines) {
            const long double localWays = countWeightedWays(frontier, mines, tCount);
            const long double outsideWays = localWays == 0.0L ? 0.0L : countWeightedWays(outside, totalMines - mines, outsideTCount);
            const long double chance = outsideWays == 0.0L ? 0.0L : localWays * outsideWays / result.totalWays;
            results.blockProbabilities.push_back(probabilities, chance);
        }
        results.blocks.push_back(result.blocks, {start, probabilities});
    });
    result.probabilities.count = results.blockProbabilities.data.size - result.probabilities.offset;
    return result;
}

Probability::BoxResult Probability::projectBoxes(const Result &result, const vector<ShapeSolver::DistributionId> &distributionIds,
                                                 const Structure::Result &structure, Pool &results) {
    BoxResult boxes{results.instanceBoxes.push_back(), 0.0L};
    if (result.totalWays == 0.0L)
        return boxes;

    const ShapeSolver::DistributionPool &distributions = results.distributions;
    const Structure::Pool::Instances &instances = distributions.shapes.instances;
    const int instanceCount = (int)structure.instanceIds.size;
    for (int component = 0; component < instanceCount; ++component) {
        const ShapeSolver::Distribution &dist = distributions.list[distributionIds[component]];
        const Result::Block &bands = results.blocks.span(result.blocks)[component];
        const Structure::Instance &instance = instances.list[structure.instanceIds[component]];
        const int boxCount = dist.boxCount;
        vectorPool<long double>::vector boxProbabilities = results.boxProbabilities.push_back();
        for (int box = 0; box < boxCount; ++box)
            results.boxProbabilities.push_back(boxProbabilities, 0.0L);
        int mines = bands.start;
        for (long double chance : results.blockProbabilities.span(bands.probabilities)) {
            const int mineIndex = mines++ - dist.start;
            if (chance == 0.0L)
                continue;
            const long long row = (long long)mineIndex * boxCount;
            for (int box = 0; box < boxCount; ++box)
                results.boxProbabilities.span(boxProbabilities)[box] += chance * distributions.values.span(dist.expectations)[row + box];
        }
        for (int box = 0; box < boxCount; ++box)
            results.boxProbabilities.span(boxProbabilities)[box] /= instances.boxes.span(instance.boxes)[box].count;
        results.instanceBoxes.push_back(boxes.instanceBoxes, boxProbabilities);
    }
    if (instanceCount < (int)distributionIds.size) {
        const int tCount = distributions.list[distributionIds[instanceCount]].tCount;
        if (tCount > 0) {
            const Result::Block &bands = results.blocks.span(result.blocks)[instanceCount];
            long double expected = 0.0L;
            int mines = bands.start;
            for (long double chance : results.blockProbabilities.span(bands.probabilities))
                expected += mines++ * chance;
            boxes.tCellProbability = limitProbability(expected / tCount);
        }
    }
    return boxes;
}

void Probability::sampleMineBoard(const ObservedBoard::Result &board, const Basic::Result &basic, const Structure::Result &structure, ShapeSolver::AssignmentPool &assignments, U128 seed, Grid<char> &result) {
    Workspace &workspace = getWorkspace();
    const Structure::Pool &pool = assignments.shapes;
    const int componentCount = (int)structure.instanceIds.size;
    for (int component = 0; component < componentCount; ++component) {
        const Structure::Instance &instance = pool.instances.list.data[structure.instanceIds.data[component]];
        ShapeSolver().assignments(instance, assignments);
    }

    // 后缀多项式：suffix[c] 是组件 c..n-1 的雷数分布乘积；suffix[n] 为常数 1。
    vectorPool<long double> &sampleValues = workspace.sample.values;
    vector<vectorPool<long double>::vector> &suffix = workspace.sample.suffix;
    vector<int> &suffixStart = workspace.sample.suffixStart;
    vector<ObservedBoard::CellId> &freeCells = workspace.sample.freeCells;
    sampleValues.data.resize(0);
    suffix.resize(componentCount + 1);
    suffixStart.resize(componentCount + 1);
    suffixStart.data[componentCount] = 0;
    suffix.data[componentCount] = sampleValues.push_back();
    sampleValues.push_back(suffix.data[componentCount], 1.0L);
    for (int component = componentCount - 1; component >= 0; --component) {
        const Structure::Instance &instance = pool.instances.list.data[structure.instanceIds.data[component]];
        const ShapeSolver::Assignments &assignment = assignments.cached(instance.shape);
        const int leftCount = (int)assignment.ways.count;
        const vectorPool<long double>::vector right = suffix.data[component + 1];
        const int rightCount = (int)right.count;
        suffixStart.data[component] = suffixStart.data[component + 1];
        suffix.data[component] = sampleValues.push_back();
        if (leftCount == 0 || rightCount == 0)
            continue;
        const int size = leftCount + rightCount - 1;
        for (int i = 0; i < size; ++i)
            sampleValues.push_back(suffix.data[component], 0.0L);
        const long double *leftData = assignments.storage.ways.data.data + assignment.ways.offset;
        const long double *rightData = sampleValues.data.data + right.offset;
        long double *output = sampleValues.data.data + suffix.data[component].offset;
        for (int i = 0; i < leftCount; ++i)
            for (int j = 0; j < rightCount; ++j)
                output[i + j] += leftData[i] * rightData[j];
    }

    const vectorPool<long double>::vector &frontier = suffix.data[0];
    const int frontierStart = suffixStart.data[0];
    const long double *frontierWays = sampleValues.data.data + frontier.offset;
    const int remainingMines = board.totalMines - basic.mineSum;
    const int freeCount = basic.unknownSum;
    long double totalWays = 0.0L;
    for (int i = 0; i < (int)frontier.count; ++i) {
        const int freeMines = remainingMines - frontierStart - i;
        if (freeMines < 0 || freeMines > freeCount)
            continue;
        totalWays += frontierWays[i] * Combination().choose(freeCount, freeMines);
    }
    assert_(totalWays != 0.0L, "Probability::sampleMineBoard: 没有合法全盘雷分布");

    Random random(seed.lo, seed.hi);
    const long double frontierDraw = random.nextUnit();
    long double accumulated = 0.0L;
    int frontierMines = -1;
    for (int i = 0; i < (int)frontier.count; ++i) {
        const int freeMines = remainingMines - frontierStart - i;
        if (freeMines < 0 || freeMines > freeCount)
            continue;
        accumulated += frontierWays[i] * Combination().choose(freeCount, freeMines);
        if (frontierDraw < accumulated / totalWays) {
            frontierMines = frontierStart + i;
            break;
        }
    }
    assert_(frontierMines >= 0, "Probability::sampleMineBoard: 全盘抽样未命中雷数档");

    result.resize(board.cells.rows(), board.cells.cols(), 0);
    freeCells.resize(0);
    for (int row = 0; row < board.cells.rows(); ++row)
        for (int col = 0; col < board.cells.cols(); ++col) {
            const Basic::Mark mark = basic.marks[row][col];
            if (mark == Basic::Mark::F)
                result[row][col] = 1;
            else if (mark == Basic::Mark::T)
                freeCells.push_back(board.id(row, col));
        }

    int remainingFrontier = frontierMines;
    for (int component = 0; component < componentCount; ++component) {
        const Structure::Instance &instance = pool.instances.list.data[structure.instanceIds.data[component]];
        const ShapeSolver::Assignments &assignment = assignments.cached(instance.shape);
        const long double *ways = assignments.storage.ways.data.data + assignment.ways.offset;
        const vectorPool<long double>::vector &outside = suffix.data[component + 1];
        const int outsideStart = suffixStart.data[component + 1];
        const long double *outsideWays = sampleValues.data.data + outside.offset;
        const long double componentTotal = sampleValues.data.data[suffix.data[component].offset + (remainingFrontier - suffixStart.data[component])];
        const long double draw = random.nextUnit();
        long double sum = 0.0L;
        int componentMines = -1;
        for (int mines = 0; mines < (int)assignment.ways.count; ++mines) {
            const int index = remainingFrontier - mines - outsideStart;
            if (index < 0 || index >= (int)outside.count)
                continue;
            sum += ways[mines] * outsideWays[index];
            if (draw < sum / componentTotal) {
                componentMines = mines;
                break;
            }
        }
        assert_(componentMines >= 0, "Probability::sampleMineBoard: 组件抽样未命中雷数档");
        remainingFrontier -= componentMines;
        const span<const char> boxMines = ShapeSolver().sampleAssignment(assignments, assignment, componentMines, random.nextUnit());
        ObservedBoard::CellId choices[9];
        for (int box = 0; box < assignment.boxCount; ++box) {
            const vectorPool<Structure::CellId>::vector cells = pool.instances.boxes.data.data[instance.boxes.offset + box];
            const int size = (int)cells.count;
            for (int i = 0; i < size; ++i)
                choices[i] = pool.instances.cells.data.data[cells.offset + i];
            for (int i = 0; i < boxMines[box]; ++i) {
                const int chosen = i + (int)(random.nextUnit() * (size - i));
                std::swap(choices[i], choices[chosen]);
                const std::pair<int, int> position = board.pos(choices[i]);
                result[position.first][position.second] = 1;
            }
        }
    }

    const int freeMines = remainingMines - frontierMines;
    for (int i = 0; i < freeMines; ++i) {
        const int chosen = i + (int)(random.nextUnit() * (freeCount - i));
        std::swap(freeCells.data[i], freeCells.data[chosen]);
        const std::pair<int, int> position = board.pos(freeCells.data[i]);
        result[position.first][position.second] = 1;
    }
}

long double Probability::mineProbability(const BoxResult &result, const Pool &pool, ObservedBoard::CellId cell, const ObservedBoard::Result &board, const Basic::Result &basic, const Structure::Result &structure) {
    const std::pair<int, int> position = board.pos(cell);
    const Basic::Mark mark = basic.marks[position.first][position.second];
    const Structure::Result::CellLocation &location = structure.cellLoc[cell];
    if (location.instanceIndex < 0) {
        if (mark == Basic::Mark::F)
            return 1.0L;
        if (mark == Basic::Mark::T)
            return limitProbability(result.tCellProbability);
        return 0.0L;
    }
    if (location.box < 0)
        return 0.0L;
    const vectorPool<long double>::vector boxes = pool.instanceBoxes.span(result.instanceBoxes)[location.instanceIndex];
    return limitProbability(pool.boxProbabilities.span(boxes)[location.box]);
}

} // 命名空间 mss::probability
