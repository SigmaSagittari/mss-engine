#pragma once

#include <algorithm>
#include <bit>
#include <limits>

#include "algo/thrp_engine/dom/dom.h"
#include "core/algorithm/neighbors.h"
#include "core/algorithm/rng.h"
#include "core/compiler.h"
#include "core/datastructure/bit_mask.h"
#include "game/position.h"

namespace mss::nn_trainer {

struct WorldPool {
    using Bits = bitMask<4>;

    struct World { Bits mines; int bv; };

    struct Result {
        vector<World> worlds;
        bool enumerated;

        Result() : enumerated(false) {}
    };

    // 每根复用一份相容局面和分配解池。调用期由驱动持有。
    struct Sampler {
        Position::Pool positions;
        Position::State position;
        probability::ShapeSolver::AssignmentPool assignments;
        Result &result;

        Sampler(const probability::ObservedBoard::Result &board, const Position::Config &config, Result &result)
            : position(Position().analyze(board, positions, config)), assignments(positions.structure), result(result) {}
    };

    Bits mask(const mss::Grid<char> &layout) {
        Bits bits;
        for (int cell = 0; cell < 256; ++cell) if (layout[0][cell]) bits.set(cell);
        return bits;
    }
    int threeBV(const mss::Grid<char> &layout) {
        Workspace &workspace = getWorkspace();
        mss::Grid<char> &digits = workspace.digits;
        digits.resize(16, 16, 0);
        mss::vector<char> &seen = workspace.seen, &covered = workspace.covered;
        seen.resize(256); covered.resize(256);
        std::fill_n(seen.data, 256, 0); std::fill_n(covered.data, 256, 0);
        for (int cell = 0; cell < 256; ++cell) {
            if (layout[0][cell]) digits[0][cell] = 9;
            else mss::forEachAdjacent(cell / 16, cell % 16, 16, 16, [&](int y, int x) { digits[0][cell] += layout[y][x]; });
        }
        int bv = 0;
        mss::vector<int> &queue = workspace.queue;
        for (int cell = 0; cell < 256; ++cell) {
            if (digits[0][cell] || seen[cell]) continue;
            ++bv; queue.resize(0); queue.push_back(cell); seen[cell] = 1;
            for (int at = 0; at < (int)queue.size; ++at) {
                const int zero = queue[at]; covered[zero] = 1;
                mss::forEachAdjacent(zero / 16, zero % 16, 16, 16, [&](int y, int x) {
                    const int near = y * 16 + x; covered[near] = 1;
                    if (!digits[0][near] && !seen[near]) { seen[near] = 1; queue.push_back(near); }
                });
            }
        }
        for (int cell = 0; cell < 256; ++cell) bv += !layout[0][cell] && !covered[cell];
        return bv;
    }
    bool accepted(const mss::Grid<char> &layout, int bv) {
        // 严格大于 160%，DOM 必须小于 5*3BV/8；全盘未揭且无实旗。
        return mss::ThrPDom().minimum(layout, (5 * bv - 1) / 8).found();
    }
    int uniform(mss::Random &random, int count) {
        constexpr unsigned long long largest = std::numeric_limits<unsigned long long>::max();
        const unsigned long long limit = largest - largest % count;
        unsigned long long bits;
        do { bits = random.next(); } while (bits >= limit);
        return bits % count;
    }

    // 进入采样前只调用一次。小总体全部枚举，其余按 ensure() 需要逐批补图。停止时返回 false。
    template <typename Stop>
    bool prepare(Sampler &sampler, int enumerationLimit, bool highPotential, U128 seed, int paid, const Stop &stop) {
        if (!enumerationLimit || Position().countWays(sampler.position, sampler.positions) >= enumerationLimit) return true;
        Result &result = sampler.result;
        result.enumerated = true;
        if (!enumerate(sampler, result, highPotential, stop)) {
            result.worlds.resize(0);
            result.enumerated = false;
            return false;
        }
        shuffle(result, {splitmix64(seed.lo ^ paid), splitmix64(seed.hi ^ splitmix64(paid))});
        return true;
    }

    // 每张图独立派生拒绝采样的随机流。停止时保留已完成的连续前缀。
    template <typename Stop>
    bool ensure(Sampler &sampler, int count, bool highPotential, U128 seed, int paid, const Stop &stop) {
        vector<World> &worlds = sampler.result.worlds;
        if (sampler.result.enumerated) return count <= (int)worlds.size;
        Grid<char> &layout = getWorkspace().layout;
        const Position::State &position = sampler.position;
        while ((int)worlds.size < count) {
            const unsigned long long world = worlds.size;
            Random random(splitmix64(seed.lo ^ splitmix64(paid) ^ world),
                          splitmix64(seed.hi ^ splitmix64(world ^ 0xd2777e21ea0332ddULL)));
            for (;;) {
                if (stop()) return false;
                probability::Probability().sampleMineBoard(position.board, position.basic, position.structure,
                                                           sampler.assignments, {random.next(), random.next()}, layout);
                const int bv = threeBV(layout);
                if (highPotential && !accepted(layout, bv)) continue;
                worlds.push_back({mask(layout), bv});
                break;
            }
        }
        return true;
    }

private:
    struct Workspace {
        vector<int> queue;
        vector<char> seen, covered;
        Grid<char> layout, digits;
        struct Enumeration {
            vector<probability::ShapeSolver::Assignments> assignments;
            vector<int> freeCells, suffixMin, suffixMax;
        } enumeration;
    };

    MSS_NOINLINE Workspace &getWorkspace() {
        static thread_local Workspace workspace;
        return workspace;
    }

    void shuffle(Result &result, U128 seed) {
        Random random(seed.lo, seed.hi);
        for (int i = (int)result.worlds.size - 1; i > 0; --i) std::swap(result.worlds[i], result.worlds[uniform(random, i + 1)]);
    }

    void appendWorld(Result &result, const mss::Grid<char> &layout, bool high) {
        const int bv = threeBV(layout);
        if (!high || accepted(layout, bv)) result.worlds.push_back({mask(layout), bv});
    }
    template <typename Stop>
    bool enumerate(Sampler &sampler, Result &result, bool highPotential, const Stop &stop) {
        // countWays 已同步求解结构；每个 Shape 只取一次完整 Box 雷数解，再展开格内组合。
        Workspace &workspace = getWorkspace();
        mss::vector<mss::probability::ShapeSolver::Assignments> &solutions = workspace.enumeration.assignments;
        mss::vector<int> &freeCells = workspace.enumeration.freeCells;
        mss::vector<int> &suffixMin = workspace.enumeration.suffixMin, &suffixMax = workspace.enumeration.suffixMax;
        Grid<char> &layout = workspace.layout;
        mss::Position::State &position = sampler.position;
        mss::Position::Pool &positions = sampler.positions;
        mss::probability::ShapeSolver::AssignmentPool &assignments = sampler.assignments;
        const mss::probability::Structure::Pool::Instances &instances = positions.structure.instances;
        const int count = (int)position.structure.instanceIds.size;
        solutions.resize(count); freeCells.resize(0); layout.resize(16, 16, 0);
        position.basic.tCells([&](int cell) { freeCells.push_back(cell); });
        for (int cell = 0; cell < 256; ++cell) layout[0][cell] = position.basic.marks[0][cell] == mss::probability::Basic::Mark::F;
        suffixMin.resize(count + 1); suffixMax.resize(count + 1);
        suffixMin[count] = 0; suffixMax[count] = (int)freeCells.size;
        for (int i = count - 1; i >= 0; --i) {
            const mss::probability::Structure::Instance &instance = instances.list[position.structure.instanceIds[i]];
            solutions[i] = mss::probability::ShapeSolver().assignments(instance, assignments);
            int minimum = 256, maximum = 0;
            for (const mss::probability::ShapeSolver::Assignment &entry : assignments.storage.entries.span(solutions[i].entries)) {
                minimum = std::min(minimum, entry.mineCount); maximum = std::max(maximum, entry.mineCount);
            }
            suffixMin[i] = suffixMin[i + 1] + minimum; suffixMax[i] = suffixMax[i + 1] + maximum;
        }
        auto enumerateFree = [&]<typename Self>(Self &self, int start, int remaining) -> bool {
            if (stop()) return false;
            if (remaining == 0) { appendWorld(result, layout, highPotential); return !stop(); }
            for (int i = start; i <= (int)freeCells.size - remaining; ++i) {
                layout[0][freeCells[i]] = 1;
                const bool ok = self(self, i + 1, remaining - 1);
                layout[0][freeCells[i]] = 0;
                if (!ok) return false;
            }
            return true;
        };
        auto enumerateInstances = [&]<typename Self>(Self &self, int index, int remaining) -> bool {
            if (stop()) return false;
            if (index == count) return enumerateFree(enumerateFree, 0, remaining);
            const mss::probability::Structure::Instance &instance = instances.list[position.structure.instanceIds[index]];
            const mss::probability::ShapeSolver::Assignments &solution = solutions[index];
            for (const mss::probability::ShapeSolver::Assignment &entry : assignments.storage.entries.span(solution.entries)) {
                const int left = remaining - entry.mineCount;
                if (left < suffixMin[index + 1] || left > suffixMax[index + 1]) continue;
                auto enumerateBoxes = [&]<typename BoxSelf>(BoxSelf &boxSelf, int box) -> bool {
                    if (stop()) return false;
                    if (box == solution.boxCount) return self(self, index + 1, left);
                    const mss::vectorPool<int>::vector cells = instances.boxes.span(instance.boxes)[box];
                    const int mines = assignments.storage.boxMines.data[solution.boxMines.offset + entry.boxMinesOffset + box];
                    auto enumerateCells = [&]<typename CellSelf>(CellSelf &cellSelf, int start, int needed) -> bool {
                        if (needed == 0) return boxSelf(boxSelf, box + 1);
                        for (int i = start; i <= (int)cells.count - needed; ++i) {
                            const int cell = instances.cells.data[cells.offset + i]; layout[0][cell] = 1;
                            const bool ok = cellSelf(cellSelf, i + 1, needed - 1);
                            layout[0][cell] = 0;
                            if (!ok) return false;
                        }
                        return true;
                    };
                    return enumerateCells(enumerateCells, 0, mines);
                };
                if (!enumerateBoxes(enumerateBoxes, 0)) return false;
            }
            return true;
        };
        if (!enumerateInstances(enumerateInstances, 0, position.board.totalMines - position.basic.mineSum)) return false;
        // 固定为按格号依次取安全/雷的顺序，使已有 IOEMC004 的 shuffle seed 仍可还原同一图序。
        if (result.worlds.size < 2) return true;
        std::sort(result.worlds.data, result.worlds.data + result.worlds.size, [](const World &a, const World &b) {
            for (int word = 0; word < 4; ++word) {
                const unsigned long long difference = a.mines.word(word) ^ b.mines.word(word);
                if (difference) return (a.mines.word(word) & (1ULL << std::countr_zero(difference))) == 0;
            }
            return false;
        });
        return true;
    }
};

} // 命名空间 mss::nn_trainer
