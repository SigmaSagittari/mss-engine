#include "algo/thrp_engine/dom/dom.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <type_traits>

#include "algo/thrp_engine/dom/frontier_solver.h"
#include "core/compiler.h"
#include "core/datastructure/bit_mask.h"

namespace mss::thrp_dom {

void ClickGraph::Scopes::clear() {
    parts.size = 0;
    values.data.size = 0;
}

void ClickGraph::Scopes::append(span<const int> items) {
    vectorPool<int>::vector part{values.data.size, (size_t)items.size};
    values.data.resize(part.offset + part.count);
    if (items.size) std::memcpy(values.data.data + part.offset, items.data, part.count * sizeof(int));
    parts.push_back(part);
}

} // 命名空间 mss::thrp_dom

namespace mss {

using namespace thrp_dom;

template <int Words> struct ThrPDom::Engine {
private:
    static constexpr int capacity = Words * 64;
    static constexpr int flagCapacity = std::numeric_limits<std::uint16_t>::digits;

    struct BaseDescription {
        enum class Kind { Zero, Single } kind;
        int representative;
    };

    struct Model : ClickGraph {
        uint8_t mines[capacity];
        int8_t numbers[capacity];
        int candidateIndex[capacity];
        vector<int> mineCells;
        vector<BaseDescription> baseDescriptions;
        ClickGraph::Scopes zeros;
    };

    using StateMask = ThrPCells<Words>;

public:
    Result evaluate(const ThrPBoard &board, const Model &model, const StateMask &shown, const StateMask &flags, int budget, int wrongFlags, bool partial) {
        Workspace &workspace = getWorkspace();
        if (!partial && board.mines <= flagCapacity && exceedsBudget(model, shown, flags, budget - wrongFlags)) return {overBudget, false};
        ClickGraph &remaining = workspace.model.remaining;
        ClickGraph (&reduced)[2] = workspace.model.reduced;
        ClickGraph &ordered = workspace.model.ordered;
        int paidSeed;
        remainingModel(board, model, shown, flags, remaining, paidSeed);
        const ClickGraph &input = reduce(remaining, reduced);
        chooseOrder(board, input, ordered);
        const int distance = FrontierSolver().compute(ordered, budget - wrongFlags + paidSeed);
        return {distance < 0 ? overBudget : wrongFlags + distance - paidSeed, true};
    }

    int closed(const Grid<char> &mines, int budget) {
        Workspace &workspace = getWorkspace();
        Model &model = workspace.model.layout;
        const int rows = mines.rows(), cols = mines.cols(), cells = rows * cols;
        const char *layout = mines[0];
        int count = 0;
        for (int cell = 0; cell < cells; ++cell) {
            model.mines[cell] = layout[cell];
            count += model.mines[cell];
        }
        const bool rebuild = workspace.build.rows != rows || workspace.build.cols != cols;
        const ThrPBoard board(rows, cols, count, workspace.build.neighbors, rebuild);
        workspace.build.rows = rows;
        workspace.build.cols = cols;
        build(board, {}, model);
        return evaluate(board, model, {}, {}, budget, 0, false).clicks;
    }

    Result observed(const ThrPGeometry<Words> &geometry, const StateMask &mines, const ThrPView<Words> &view, int budget) {
        const int wrongFlags = (view.flags & ~mines).popcount();
        if (wrongFlags > budget) return {overBudget, false};
        const StateMask *neighbors = geometry.adjacent;
        bool partial = false;
        view.revealed.forEachSetBit([&](int cell) {
            if (!(neighbors[cell] & mines).any() && (neighbors[cell] & ~view.revealed).any()) partial = true;
        });
        Workspace &workspace = getWorkspace();
        Model &model = workspace.model.layout;
        std::fill_n(model.mines, geometry.board.cells, 0);
        mines.forEachSetBit([&](int cell) { model.mines[cell] = 1; });
        // 错旗或人工修改会挡住展开。部分开零时直接按仍盖住的零格建立连通区。
        build(geometry.board, partial ? view.revealed : StateMask{}, model);
        return evaluate(geometry.board, model, view.revealed, view.flags, budget, wrongFlags, partial);
    }

    void build(const ThrPBoard &board, const StateMask &shown, Model &model) {
        const int cells = board.cells;
        const ThrPBoard::Neighbors *adjacent = board.neighbors;
        Workspace &workspace = getWorkspace();
        const uint8_t (&mineCells)[capacity] = model.mines;
        model.zeros.clear();
        model.mineCells.size = 0;
        model.baseDescriptions.size = 0;
        clearGraph(model);

        bool (&unseen)[capacity] = workspace.build.unseen;
        bool (&adjacentToZero)[capacity] = workspace.build.adjacentToZero;
        for (int cell = 0; cell < cells; ++cell) {
            int number = -1;
            if (!mineCells[cell]) {
                number = 0;
                for (int other : adjacent[cell].items()) number += mineCells[other];
            }
            model.numbers[cell] = (int8_t)number;
            unseen[cell] = number == 0 && !shown.test(cell);
            adjacentToZero[cell] = false;
        }

        int (&component)[capacity] = workspace.build.component;
        int (&stack)[capacity] = workspace.build.stack;
        for (int start = 0; start < cells; ++start) {
            if (!unseen[start]) continue;
            unseen[start] = false;
            int top = 0, count = 0;
            stack[top++] = start;
            while (top) {
                const int cell = stack[--top];
                component[count++] = cell;
                for (int other : adjacent[cell].items()) {
                    if (!mineCells[other]) adjacentToZero[other] = true;
                    if (unseen[other]) {
                        unseen[other] = false;
                        stack[top++] = other;
                    }
                }
            }
            // 每个零区从下标最小的格开始，因此生成顺序即为零区顺序。
            std::sort(component, component + count);
            model.zeros.append({component, count});
        }

        for (int cell = 0; cell < cells; ++cell) {
            if (model.numbers[cell] > 0) {
                model.candidateIndex[cell] = (int)model.candidates.size;
                model.candidates.push_back(cell);
            } else model.candidateIndex[cell] = -1;
            if (mineCells[cell]) model.mineCells.push_back(cell);
        }

        int (&scope)[capacity] = workspace.build.scope;
        for (size_t i = 0; i < model.candidates.size; ++i) {
            const int count = adjacentCandidates(model, adjacent[model.candidates[i]].items(), scope);
            model.graph.append({scope, count});
        }
        for (int z = 0; z < model.zeros.size(); ++z) {
            StateMask boundary{};
            const span<const int> opening = model.zeros[z];
            for (int zero : opening) {
                for (int cell : adjacent[zero].items()) {
                    const int id = model.candidateIndex[cell];
                    if (id >= 0) boundary.set(id);
                }
            }
            const int count = unpack(boundary, scope);
            model.zeroScopes.append({scope, count});
            model.baseScopes.append({scope, count});
            model.baseDescriptions.push_back({BaseDescription::Kind::Zero, opening[0]});
        }
        for (size_t i = 0; i < model.mineCells.size; ++i) {
            const int count = adjacentCandidates(model, adjacent[model.mineCells[i]].items(), scope);
            model.mineScopes.append({scope, count});
        }
        for (int cell = 0; cell < cells; ++cell) {
            if (model.numbers[cell] <= 0 || shown.test(cell) || adjacentToZero[cell]) continue;
            const int count = adjacentCandidates(model, adjacent[cell].items(), scope);
            scope[count] = model.candidateIndex[cell];
            std::sort(scope, scope + count + 1);
            model.baseScopes.append({scope, count + 1});
            model.baseDescriptions.push_back({BaseDescription::Kind::Single, cell});
        }
    }

    // 双击覆盖可能重复；给每个基本单元分配权，再按有限的插旗数放宽可用双击。
    bool exceedsBudget(const Model &layout, const StateMask &shown, const StateMask &flags, int budget) {
        constexpr int weight = 840;
        Workspace &workspace = getWorkspace();
        BoundUnit (&units)[capacity] = workspace.bound.units;
        StateMask (&cover)[capacity] = workspace.bound.cover;
        const int centerCount = (int)layout.candidates.size;
        std::fill_n(cover, centerCount, StateMask{});
        int unitCount = 0;
        for (int id = 0; id < layout.baseScopes.size(); ++id) {
            const BaseDescription &base = layout.baseDescriptions[id];
            if (shown.test(base.representative)) continue;
            const int own = base.kind == BaseDescription::Kind::Single ? layout.candidateIndex[base.representative] : -1;
            const span<const int> centers = layout.baseScopes[id];
            int count = 0;
            for (int center : centers) {
                if (center == own) continue;
                cover[center].set(unitCount);
                ++count;
            }
            units[unitCount++] = {centers, own, count, 0};
        }
        if (unitCount <= budget) return false;

        int (&gain)[capacity] = workspace.bound.gain;
        int (&weights)[capacity] = workspace.bound.weights;
        std::uint16_t (&needed)[capacity] = workspace.bound.needed;
        std::fill_n(needed, centerCount, 0);
        for (int center = 0; center < centerCount; ++center) {
            gain[center] = cover[center].popcount();
            weights[center] = weight;
        }
        int flagCount = 0;
        for (int id = 0; id < (int)layout.mineCells.size; ++id) {
            if (flags.test(layout.mineCells[id])) continue;
            const unsigned bit = 1U << flagCount++;
            const span<const int> centers = layout.mineScopes[id];
            int useful = 0;
            for (int center : centers) useful += gain[center] > 0;
            if (!useful) continue;
            for (int center : centers) {
                if (!gain[center]) continue;
                weights[center] += weight / useful;
                needed[center] |= bit;
            }
        }
        int (&order)[capacity] = workspace.bound.order;
        int (&left)[capacity] = workspace.bound.left;
        for (int i = 0; i < unitCount; ++i) {
            order[i] = i;
            for (int center : units[i].centers)
                if (center != units[i].own) units[i].overlap += gain[center] - 1;
        }
        for (int pass = 0; pass < 5; ++pass) {
            if (pass == 1) std::reverse(order, order + unitCount);
            if (pass >= 2)
                std::sort(order, order + unitCount, [&](int a, int b) {
                    const BoundUnit &x = units[a], &y = units[b];
                    if (pass == 2 && x.overlap != y.overlap) return x.overlap < y.overlap;
                    if (x.count != y.count) return x.count < y.count;
                    if (x.overlap != y.overlap) return pass == 4 ? x.overlap > y.overlap : x.overlap < y.overlap;
                    return a < b;
                });
            std::copy_n(weights, centerCount, left);
            int total = 0;
            for (int k = 0; k < unitCount; ++k) {
                const BoundUnit &unit = units[order[k]];
                int value = weight;
                for (int center : unit.centers)
                    if (center != unit.own) value = std::min(value, left[center]);
                total += value;
                if (total > budget * weight) return true;
                for (int center : unit.centers)
                    if (center != unit.own) left[center] -= value;
            }
        }

        auto canCover = [&](int spare, unsigned removed, unsigned considered, int clicks) {
            if (unitCount <= clicks) return true;
            int bucket[9]{};
            StateMask covered;
            for (int center = 0; center < centerCount; ++center) {
                if (gain[center] == 0 || (needed[center] & removed) || std::popcount(needed[center] & ~considered) > spare) continue;
                covered |= cover[center];
                ++bucket[gain[center]];
            }
            const int unionSize = covered.popcount();
            int maximum = 0, chords = 0;
            for (int adds = 8; adds > 1; --adds) {
                for (int j = 0; j < bucket[adds] && maximum < unionSize; ++j) {
                    maximum += adds;
                    ++chords;
                    if (unitCount + chords - std::min(maximum, unionSize) <= clicks) return true;
                }
            }
            return false;
        };
        for (int used = 0; used <= std::min(flagCount, budget); ++used) {
            if (!canCover(used, 0, 0, budget - used)) continue;
            int scores[flagCapacity]{};
            for (int center = 0; center < centerCount; ++center) {
                if (gain[center] < 2 || std::popcount(needed[center]) > used) continue;
                for (unsigned bits = needed[center]; bits; bits &= bits - 1) scores[std::countr_zero(bits)] += gain[center] - 1;
            }
            unsigned selected = 0;
            for (int j = 0; j < 2; ++j) {
                int best = -1;
                for (int i = 0; i < flagCount; ++i)
                    if (scores[i] > 0 && (best < 0 || scores[i] > scores[best])) best = i;
                if (best < 0) break;
                selected |= 1U << best;
                scores[best] = 0;
            }
            if (!selected) return false;
            for (unsigned flags = selected;; flags = (flags - 1) & selected) {
                const int spare = used - std::popcount(flags);
                if (spare >= 0 && spare <= flagCount - std::popcount(selected)
                        && canCover(spare, selected ^ flags, selected, budget - used)) return false;
                if (!flags) break;
            }
        }
        return true;
    }

    void remainingModel(const ThrPBoard &board, const Model &model, const StateMask &shown, const StateMask &flags,
                        ClickGraph &remaining, int &paidSeed) {
        const ThrPBoard::Neighbors *adjacent = board.neighbors;
        Workspace &workspace = getWorkspace();
        int (&anchors)[capacity] = workspace.restriction.anchors;
        int (&remap)[capacity] = workspace.restriction.remap;
        bool (&keep)[capacity] = workspace.restriction.keep;
        int anchorCount = 0;
        for (int i = 0; i < (int)model.candidates.size; ++i) {
            const int cell = model.candidates[i];
            bool hasHiddenNeighbor = false;
            for (int next : adjacent[cell].items()) {
                if (!shown.test(next) && !model.mines[next]) {
                    hasHiddenNeighbor = true;
                    break;
                }
            }
            keep[i] = hasHiddenNeighbor;
            if (hasHiddenNeighbor && shown.test(cell)) anchors[anchorCount++] = i;
        }
        restrictCandidates(model, keep, remap, remaining);
        const auto addOpening = [&](span<const int> scope) {
            appendRestricted(remaining.zeroScopes, scope, remap);
            remaining.baseScopes.append(remaining.zeroScopes[remaining.zeroScopes.size() - 1]);
        };
        for (int i = 0; i < model.zeros.size(); ++i)
            if (!shown.test(model.zeros[i][0])) addOpening(model.zeroScopes[i]);
        paidSeed = anchorCount > 0;
        if (paidSeed) addOpening({anchors, anchorCount});
        for (int i = model.zeros.size(); i < model.baseScopes.size(); ++i)
            if (!shown.test(model.baseDescriptions[i].representative)) appendRestricted(remaining.baseScopes, model.baseScopes[i], remap);
        for (int i = 0; i < (int)model.mineCells.size; ++i) {
            if (flags.test(model.mineCells[i])) remaining.mineScopes.append({});
            else appendRestricted(remaining.mineScopes, model.mineScopes[i], remap);
        }
    }

    const ClickGraph &reduce(const ClickGraph &original, ClickGraph (&models)[2]) {
        Workspace &workspace = getWorkspace();
        Relations &relations = workspace.reduction.relations;
        bool (&keep)[capacity] = workspace.restriction.keep;
        int (&remap)[capacity] = workspace.restriction.remap;
        const ClickGraph *current = &original;
        int next = 0;
        for (;;) {
            const ClickGraph &model = *current;
            const int q = (int)model.candidates.size;
            calculateRelations(model, relations);
            std::fill_n(keep, q, true);
            int removed = 0;
            for (int victim = 0; victim < q; ++victim) {
                relations.propagation[victim].forEachSetBit([&](int replacement) {
                    if (keep[victim] && keep[replacement] && swapDominated(relations, victim, replacement)) {
                        keep[victim] = false;
                        ++removed;
                    }
                });
            }
            if (!removed) {
                if (!removeLeftClickDominated(model, relations, keep)) return model;
            }
            // 删除保持替代关系，或只缩小邻域，批内其余删除仍有效。
            ClickGraph &output = models[next];
            restrictCandidates(model, keep, remap, output);
            restrictScopes(model.zeroScopes, remap, output.zeroScopes);
            restrictScopes(model.mineScopes, remap, output.mineScopes);
            restrictScopes(model.baseScopes, remap, output.baseScopes);
            current = &output;
            next ^= 1;
        }
    }

    // 单行或单列扫掠沿用参考版的评分和并列顺序。
    int sweepRank(const ThrPBoard &board, int cell, int sweep) {
        const int row = cell / board.cols;
        const int col = cell % board.cols;
        const int line = sweep < 2 ? col : row;
        const int along = sweep < 2 ? row : col;
        const int lines = sweep < 2 ? board.cols : board.rows;
        const int length = sweep < 2 ? board.rows : board.cols;
        return ((sweep & 1) ? lines - 1 - line : line) * length + along;
    }

    void chooseOrder(const ThrPBoard &board, const ClickGraph &model, ClickGraph &output) {
        Workspace &workspace = getWorkspace();
        const int q = (int)model.candidates.size;
        int (&bestOrder)[capacity] = workspace.order.bestOrder;
        int (&byRank)[capacity] = workspace.order.byRank;
        int (&order)[capacity] = workspace.order.order;
        int (&inverse)[capacity] = workspace.order.inverse;
        int (&graphDelta)[capacity] = workspace.order.graphDelta;
        int (&factorDelta)[capacity] = workspace.order.factorDelta;
        struct Score {
            int weightedWidth;
            int totalWidth;
            uint64_t work;
            bool operator<(const Score &other) const {
                if (weightedWidth != other.weightedWidth) return weightedWidth < other.weightedWidth;
                if (totalWidth != other.totalWidth) return totalWidth < other.totalWidth;
                return work < other.work;
            }
        };
        // 因子各占一个棋盘格，其覆盖中心与它的扫掠排名相差至多线长加一。
        // 最短边至多 22 格，所以同时活跃的因子至多 47 个。窄盘沿用原来的扫掠次序。
        const int width = std::max(64 / 3, std::min(board.rows, board.cols));
        const int firstSweep = board.rows <= width ? 0 : 2;
        const int sweepEnd = board.cols <= width ? 4 : 2;
        auto measure = [&](int sweep) {
            std::fill_n(byRank, board.cells, -1);
            for (int i = 0; i < q; ++i) byRank[sweepRank(board, model.candidates[i], sweep)] = i;
            int n = 0;
            for (int i = 0; i < board.cells; ++i) {
                const int old = byRank[i];
                if (old < 0) continue;
                inverse[old] = n;
                order[n++] = old;
            }
            std::fill_n(graphDelta, q, 0);
            std::fill_n(factorDelta, q, 0);
            for (int i = 0; i < q; ++i) {
                int last = inverse[i];
                for (int other : model.graph[i]) last = std::max(last, inverse[other]);
                ++graphDelta[inverse[i]];
                --graphDelta[last];
            }
            const auto addScope = [&](span<const int> scope, int *delta) {
                int first = q, last = -1;
                for (int candidate : scope) {
                    first = std::min(first, inverse[candidate]);
                    last = std::max(last, inverse[candidate]);
                }
                if (first < last) {
                    ++delta[first];
                    --delta[last];
                }
            };
            for (int i = 0; i < model.zeroScopes.size(); ++i) addScope(model.zeroScopes[i], graphDelta);
            for (int i = 0; i < model.mineScopes.size(); ++i) addScope(model.mineScopes[i], factorDelta);
            for (int i = model.zeroScopes.size(); i < model.baseScopes.size(); ++i)
                addScope(model.baseScopes[i], factorDelta);
            int graph = 0, factors = 0, maxGraph = 0, maxTotal = 0;
            uint64_t work = 0;
            for (int i = 0; i + 1 < q; ++i) {
                graph += graphDelta[i];
                factors += factorDelta[i];
                maxGraph = std::max(maxGraph, graph);
                maxTotal = std::max(maxTotal, graph + factors);
                const uint64_t step = uint64_t{1} << std::min(graph + factors, 60);
                work = std::min(work, std::numeric_limits<uint64_t>::max() - step) + step;
            }
            return Score{maxTotal + maxGraph, maxTotal, work};
        };
        Score best = measure(firstSweep);
        std::copy_n(order, q, bestOrder);
        for (int sweep = firstSweep + 1; sweep < sweepEnd; ++sweep) {
            const Score score = measure(sweep);
            if (!(score < best)) continue;
            best = score;
            std::copy_n(order, q, bestOrder);
        }
        orderModel(model, bestOrder, output);
    }


private:
    struct Relations {
        StateMask propagation[capacity], baseFactors[capacity];
        // 每个中心占 mineWords 个字，按本盘待处理的雷因子数确定宽度。
        vector<std::uint64_t> mineFactors;
        int mineWords;
    };

    struct BoundUnit {
        span<const int> centers;
        int own, count, overlap;
    };

    struct Workspace {
        struct {
            Model layout;
            ClickGraph remaining, reduced[2], ordered;
        } model;

        // 尺寸相同的闭盘共用邻域表。零行零列表示尚未建表。
        struct Build {
            int rows, cols;
            ThrPBoard::Neighbors neighbors[capacity];
            bool unseen[capacity], adjacentToZero[capacity];
            int component[capacity], stack[capacity], scope[capacity];

            Build() : rows(0), cols(0) {}
        } build;
        // 危险：exceedsBudget 初始化有效的中心和基本单元，避免在栈上建立整盘缓冲。
        struct {
            BoundUnit units[capacity];
            StateMask cover[capacity];
            int gain[capacity], weights[capacity], order[capacity], left[capacity];
            std::uint16_t needed[capacity];
        } bound;
        struct {
            int anchors[capacity], remap[capacity];
            bool keep[capacity];
        } restriction;
        struct {
            Relations relations;
            int privateMines[capacity], adjacent[capacity], baseIds[capacity];
            uint64_t localEdges[capacity], localBaseHits[capacity];
        } reduction;
        struct {
            int bestOrder[capacity], byRank[capacity], order[capacity], inverse[capacity];
            int graphDelta[capacity], factorDelta[capacity];
        } order;
    };

    MSS_NOINLINE Workspace &getWorkspace() {
        static thread_local Workspace workspace;
        return workspace;
    }

    int adjacentCandidates(const Model &model, span<const int> adjacent, int *output) {
        int count = 0;
        for (int other : adjacent) {
            const int id = model.candidateIndex[other];
            if (id >= 0) output[count++] = id;
        }
        return count;
    }

    void clearGraph(ClickGraph &model) {
        model.candidates.size = 0;
        model.graph.clear();
        model.zeroScopes.clear();
        model.mineScopes.clear();
        model.baseScopes.clear();
    }

    void appendRestricted(ClickGraph::Scopes &out, span<const int> source, const int *remap) {
        vectorPool<int>::vector part = out.values.push_back();
        vector<int> &values = out.values.data;
        values.resize(part.offset + source.size);
        for (int at : source) {
            const int mapped = remap[at];
            if (mapped >= 0) values[part.offset + part.count++] = mapped;
        }
        // 保留空区间，因子编号依赖各区间的位置。
        values.size = part.offset + part.count;
        out.parts.push_back(part);
    }

    void restrictScopes(const ClickGraph::Scopes &source, const int *remap, ClickGraph::Scopes &output) {
        for (int i = 0; i < source.size(); ++i) appendRestricted(output, source[i], remap);
    }

    void restrictCandidates(const ClickGraph &model, const bool *keep, int *remap, ClickGraph &output) {
        clearGraph(output);
        for (int old = 0; old < (int)model.candidates.size; ++old) {
            if (keep[old]) {
                remap[old] = (int)output.candidates.size;
                output.candidates.push_back(model.candidates[old]);
            } else remap[old] = -1;
        }
        for (int old = 0; old < (int)model.candidates.size; ++old)
            if (keep[old]) appendRestricted(output.graph, model.graph[old], remap);
    }

    void orderModel(const ClickGraph &model, const int *order, ClickGraph &output) {
        Workspace &workspace = getWorkspace();
        clearGraph(output);
        int (&inverse)[capacity] = workspace.order.inverse;
        const int n = (int)model.candidates.size;
        for (int i = 0; i < n; ++i) {
            inverse[order[i]] = i;
            output.candidates.push_back(model.candidates[order[i]]);
        }
        const auto append = [&](ClickGraph::Scopes &to, span<const int> source) {
            vector<int> &values = to.values.data;
            const vectorPool<int>::vector part{values.size, (size_t)source.size};
            values.resize(part.offset + part.count);
            for (int i = 0; i < source.size; ++i) values[part.offset + i] = inverse[source[i]];
            if (part.count > 1) std::sort(values.data + part.offset, values.data + part.offset + part.count);
            to.parts.push_back(part);
        };
        for (int i = 0; i < n; ++i) append(output.graph, model.graph[order[i]]);
        for (int i = 0; i < model.zeroScopes.size(); ++i) append(output.zeroScopes, model.zeroScopes[i]);
        for (int i = 0; i < model.mineScopes.size(); ++i) append(output.mineScopes, model.mineScopes[i]);
        for (int i = 0; i < model.baseScopes.size(); ++i) append(output.baseScopes, model.baseScopes[i]);
    }

    void calculateRelations(const ClickGraph &model, Relations &result) {
        const int q = (int)model.candidates.size;
        std::fill_n(result.propagation, q, StateMask{});
        const int mineCount = model.mineScopes.size();
        const int words = (mineCount + 63) / 64;
        vector<std::uint64_t> &mineFactors = result.mineFactors;
        result.mineWords = words;
        mineFactors.resize(q * words);
        std::fill_n(mineFactors.data, mineFactors.size, 0);
        std::fill_n(result.baseFactors, q, StateMask{});
        for (int i = 0; i < q; ++i)
            for (int other : model.graph[i]) result.propagation[i].set(other);
        // 同一零区的相邻双击中心属于同一个连通分量。
        for (int i = 0; i < model.zeroScopes.size(); ++i) {
            const span<const int> scope = model.zeroScopes[i];
            StateMask unionMask{};
            for (int candidate : scope) unionMask.set(candidate);
            for (int candidate : scope) result.propagation[candidate] |= unionMask;
        }
        for (int i = 0; i < q; ++i) result.propagation[i].reset(i);
        for (int f = 0; f < mineCount; ++f)
            for (int candidate : model.mineScopes[f]) mineFactors[candidate * words + f / 64] |= std::uint64_t{1} << (f % 64);
        for (int f = 0; f < model.baseScopes.size(); ++f)
            for (int candidate : model.baseScopes[f]) result.baseFactors[candidate].set(f);
    }

    // 传播邻居要保留已有的覆盖和连通关系，同时不增加插旗要求。
    bool swapDominated(const Relations &relation, int victim, int by) {
        StateMask missingBases = relation.baseFactors[victim];
        missingBases &= ~relation.baseFactors[by];
        if (missingBases.any()) return false;
        const int words = relation.mineWords;
        const std::uint64_t *ours = relation.mineFactors.data + victim * words;
        const std::uint64_t *theirs = relation.mineFactors.data + by * words;
        for (int word = 0; word < words; ++word)
            if (theirs[word] & ~ours[word]) return false;
        StateMask needed = relation.propagation[victim];
        needed.reset(by);
        needed &= ~relation.propagation[by];
        return !needed.any();
    }

    int unpack(const StateMask &bits, int *ids) {
        int count = 0;
        bits.forEachSetBit([&](int bit) { ids[count++] = bit; });
        return count;
    }

    // 删除中心后，各分量取一个代表，代表构成独立集。
    // 最大的 |独立集| 减其覆盖数，与空集的点击上界合起来用于证明删除安全。
    bool removeLeftClickDominated(const ClickGraph &model, const Relations &relation, bool *keep) {
        Workspace &workspace = getWorkspace();
        int (&privateMines)[capacity] = workspace.reduction.privateMines;
        int (&adjacent)[capacity] = workspace.reduction.adjacent;
        int (&baseIds)[capacity] = workspace.reduction.baseIds;
        uint64_t (&localEdges)[capacity] = workspace.reduction.localEdges;
        uint64_t (&localBaseHits)[capacity] = workspace.reduction.localBaseHits;
        const int q = (int)model.candidates.size;
        std::fill_n(privateMines, q, 0);
        for (int i = 0; i < model.mineScopes.size(); ++i) {
            const span<const int> scope = model.mineScopes[i];
            if (scope.size == 1) ++privateMines[scope[0]];
        }
        bool removed = false;
        for (int candidate = 0; candidate < q; ++candidate) {
            const int degree = unpack(relation.propagation[candidate], adjacent);
            const int bases = unpack(relation.baseFactors[candidate], baseIds);
            if (degree > 63 || bases > 63) continue;
            const int threshold = 2 + privateMines[candidate] - bases;
            if (threshold < 0) continue;

            for (int i = 0; i < degree; ++i) {
                uint64_t edges = 0, hits = 0;
                for (int j = 0; j < degree; ++j)
                    if (relation.propagation[adjacent[i]].test(adjacent[j])) edges |= uint64_t{1} << j;
                for (int b = 0; b < bases; ++b)
                    if (relation.baseFactors[adjacent[i]].test(baseIds[b])) hits |= uint64_t{1} << b;
                localEdges[i] = edges;
                localBaseHits[i] = hits;
            }
            int best = 0;
            if (!exceedsBound((uint64_t{1} << degree) - 1, 0, 0, threshold, best, localEdges, localBaseHits)) {
                keep[candidate] = false;
                removed = true;
            }
        }
        return removed;
    }

    bool exceedsBound(uint64_t available, int chosen, uint64_t covered, int threshold, int &best,
                      const uint64_t *edges, const uint64_t *baseHits) {
        const int hits = CountBits()(covered);
        best = std::max(best, chosen - hits);
        if (best > threshold) return true;
        if (chosen + CountBits()(available) - hits <= best) return false;

        int pivot = 0, degree = -1;
        for (uint64_t scan = available; scan; scan &= scan - 1) {
            const int vertex = std::countr_zero(scan);
            const int current = CountBits()(edges[vertex] & available);
            if (current > degree) {
                pivot = vertex;
                degree = current;
            }
        }
        available &= ~(uint64_t{1} << pivot);
        return exceedsBound(available & ~edges[pivot], chosen + 1, covered | baseHits[pivot], threshold, best, edges, baseHits)
            || exceedsBound(available, chosen, covered, threshold, best, edges, baseHits);
    }

};

template <int Words>
ThrPDom::Result ThrPDom::minimum(const ThrPGeometry<Words> &geometry, const ThrPCells<Words> &mines, const ThrPView<Words> &view, int budget) {
    return Engine<Words>().observed(geometry, mines, view, budget);
}

int ThrPDom::minimum(const Grid<char> &mines, int budget) {
    const int cells = mines.rows() * mines.cols();
    if (cells <= 128) return Engine<2>().closed(mines, budget);
    if (cells <= 256) return Engine<4>().closed(mines, budget);
    return Engine<8>().closed(mines, budget);
}

template ThrPDom::Result ThrPDom::minimum(const ThrPGeometry<2> &, const ThrPCells<2> &, const ThrPView<2> &, int);
template ThrPDom::Result ThrPDom::minimum(const ThrPGeometry<4> &, const ThrPCells<4> &, const ThrPView<4> &, int);
template ThrPDom::Result ThrPDom::minimum(const ThrPGeometry<8> &, const ThrPCells<8> &, const ThrPView<8> &, int);

} // 命名空间 mss
