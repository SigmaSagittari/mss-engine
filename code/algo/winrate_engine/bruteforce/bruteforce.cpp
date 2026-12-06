#include "algo/winrate_engine/bruteforce/bruteforce.h"

#include <algorithm>

#include "algo/probability_engine/shape_solver/shape_solver.h"
#include "core/algorithm/neighbors.h"
#include "core/algorithm/rng.h"
#include "core/compiler.h"
#include "core/datastructure/bit_mask.h"

namespace mss::winrate {

struct BruteForce::Workspace {
    struct Assignments {
        vector<probability::Structure::InstanceId> instances;
        vector<int> offsets, counts;
        vector<char> values;
    };

    Assignments assignments;
    vector<probability::ObservedBoard::CellId> candidateCells;
    vector<int> candidateAt, tCells, placed;
    BruteForceType::Layouts layouts;
};

MSS_NOINLINE BruteForce::Workspace &BruteForce::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

template <typename Assignments>
int BruteForce::enumerate(const probability::Structure::Pool::Instances &instances, const Assignments &assignments,
                          const vector<int> &candidateAt, const vector<int> &freeCells, vector<int> &placed, BruteForceType::Layouts &layouts) {
    const int mines = layouts.minesPerLayout;
    vector<int> &mineCandidates = layouts.mineCandidates;
    placed.resize(0);
    mineCandidates.resize(0);
    int count = 0;
    auto placeFree = [&]<typename Place>(const Place &self, int start, int remaining) -> void {
        if (remaining == 0) {
            if (mines != 0) {
                const long long first = mineCandidates.size;
                mineCandidates.resize(first + mines);
                std::copy_n(placed.data, mines, mineCandidates.data + first);
            }
            ++count;
            return;
        }
        for (int i = start; i <= (int)freeCells.size - remaining; ++i) {
            placed.push_back(freeCells[i]);
            self(self, i + 1, remaining - 1);
            --placed.size;
        }
    };
    auto placeBox = [&]<typename Place, typename Visit>(const Place &self, const Visit &next, int index, int start,
                                                       int box, int first, int remaining, int usedMines) -> void {
        const probability::Structure::Instance &instance = instances.list[assignments.instances[index]];
        if (remaining == 0) {
            if (box + 1 == (int)instance.boxes.count) next(next, index + 1, usedMines);
            else self(self, next, index, start, box + 1, 0, assignments.values[start + box + 1], usedMines);
            return;
        }
        const vectorPool<probability::Structure::CellId>::vector cells = instances.boxes.data[instance.boxes.offset + box];
        for (int i = first; i <= (int)cells.count - remaining; ++i) {
            placed.push_back(candidateAt[instances.cells.data[cells.offset + i]]);
            self(self, next, index, start, box, i + 1, remaining - 1, usedMines);
            --placed.size;
        }
    };
    auto visit = [&]<typename Visit>(const Visit &self, int index, int usedMines) -> void {
        if (index == (int)assignments.instances.size) {
            const int remaining = mines - usedMines;
            if (remaining >= 0 && remaining <= (int)freeCells.size) placeFree(placeFree, 0, remaining);
            return;
        }
        const probability::Structure::Instance &instance = instances.list[assignments.instances[index]];
        const int boxCount = instance.boxes.count;
        for (int assignment = 0; assignment < assignments.counts[index]; ++assignment) {
            const int start = assignments.offsets[index] + assignment * boxCount;
            int instanceMines = 0;
            for (int box = 0; box < boxCount; ++box) instanceMines += assignments.values[start + box];
            if (usedMines + instanceMines <= mines)
                placeBox(placeBox, self, index, start, 0, 0, assignments.values[start], usedMines + instanceMines);
        }
    };
    visit(visit, 0, 0);
    return count;
}

bool BruteForce::solve(Position::State &position, Position::Pool &positions, const vector<probability::ObservedBoard::CellId> &requested,
                      const Config &config, BruteForceType::Result &result) {
    result.layouts = 0;
    result.nodes = 0;
    result.moves.resize(0);
    const long double ways = Position().countWays(position, positions);
    if (ways >= config.layoutLimit) return false;

    const Position::LogicComponentResult &grouped = Position().analyzeLogicComponents(position, positions);
    const probability::ObservedBoard::Result &board = position.board;
    const probability::Basic::Result &basic = position.basic;
    const probability::Structure::Pool &shapes = positions.structure;
    const probability::Structure::Pool::Instances &instances = shapes.instances;
    Workspace &workspace = getWorkspace();
    Workspace::Assignments &assignments = workspace.assignments;
    vector<probability::Structure::InstanceId> &instanceIds = assignments.instances;
    vector<probability::ObservedBoard::CellId> &candidateCells = workspace.candidateCells;
    vector<int> &candidateAt = workspace.candidateAt;
    vector<int> &tCells = workspace.tCells;
    vector<int> &placed = workspace.placed;
    vector<int> &assignmentOffsets = assignments.offsets;
    vector<int> &assignmentCounts = assignments.counts;
    vector<char> &values = assignments.values;
    BruteForceType::Layouts &layouts = workspace.layouts;
    vector<BruteForceType::Layouts::Candidate> &candidates = layouts.candidates;
    vector<int> &neighbors = layouts.neighbors;

    instanceIds.resize(0);
    candidateCells.resize(0);
    const vector<probability::LogicComponent::Result::Component> &components = grouped.result.components;
    for (int i = 0; i < (int)components.size; ++i) {
        const probability::LogicComponent::Result::Component &component = components[i];
        for (probability::Structure::InstanceId id : grouped.pool.instanceIds.span(component.instanceIds)) {
            instanceIds.push_back(id);
            const probability::Structure::Instance &instance = instances.list[id];
            for (const vectorPool<probability::Structure::CellId>::vector &box : instances.boxes.span(instance.boxes))
                for (probability::Structure::CellId cell : instances.cells.span(box))
                    candidateCells.push_back(cell);
        }
        for (probability::ObservedBoard::CellId cell : grouped.pool.tCells.span(component.tCells))
            candidateCells.push_back(cell);
    }
    if (candidateCells.size > 1)
        std::sort(candidateCells.data, candidateCells.data + candidateCells.size);
    const int candidateCount = candidateCells.size;
    candidates.resize(0);
    neighbors.resize(0);
    candidateAt.resize(board.cells.rows() * board.cells.cols());
    std::fill_n(candidateAt.data, candidateAt.size, -1);
    tCells.resize(0);
    const probability::Basic::Mark *marks = basic.marks[0];
    for (int candidate = 0; candidate < candidateCount; ++candidate) {
        const probability::ObservedBoard::CellId cell = candidateCells[candidate];
        candidateAt[cell] = candidate;
        if (marks[cell] == probability::Basic::Mark::T)
            tCells.push_back(candidate);
    }
    for (int candidate = 0; candidate < candidateCount; ++candidate) {
        const probability::ObservedBoard::CellId cell = candidateCells[candidate];
        const int offset = neighbors.size;
        unsigned char fixedMines = 0;
        const auto [row, col] = board.pos(cell);
        forEachAdjacent(row, col, board.cells.rows(), board.cells.cols(), [&](int r, int c) {
            fixedMines += basic.marks[r][c] == probability::Basic::Mark::F;
            const int linked = candidateAt[board.id(r, c)];
            if (linked >= 0) neighbors.push_back(linked);
        });
        candidates.push_back({cell, offset, (unsigned char)(neighbors.size - offset), fixedMines});
    }

    assignmentOffsets.resize(instanceIds.size);
    assignmentCounts.resize(instanceIds.size);
    values.resize(0);
    for (int i = 0; i < (int)instanceIds.size; ++i) {
        assignmentOffsets[i] = values.size;
        assignmentCounts[i] = 0;
        const probability::Structure::Instance &instance = instances.list[instanceIds[i]];
        probability::ShapeSolver().forEachAssignment(instance, shapes, [&](const vector<char> &assignment, long double) {
            for (int box = 0; box < (int)assignment.size; ++box)
                values.push_back(assignment[box]);
            ++assignmentCounts[i];
        });
    }

    const int mines = board.totalMines - basic.mineSum;
    layouts.minesPerLayout = mines;
    vector<int> &mineCandidates = layouts.mineCandidates;
    // 概率计数只用于预留容量。编号以本次实际枚举顺序为准。
    mineCandidates.resize(0);
    mineCandidates.resize((long long)ways * mines);
    const int count = enumerate(instances, assignments, candidateAt, tCells, placed, layouts);
    vector<unsigned long long> &hashes = layouts.hashes;
    hashes.resize(count);
    for (int i = 0; i < count; ++i) hashes[i] = splitmix64(i);

    const bool scoreAll = requested.size != 0 || config.rootMode == Config::RootMode::All;
    if (count <= 1 || candidateCount > bitMask<8>::kBitCount)
        BruteForceNormal().solve(layouts, scoreAll, result);
    else
        BruteForceMultimask().solve(layouts, scoreAll, config.threads, result);
    if (requested.size != 0) {
        const probability::ObservedBoard::CellId *begin = requested.data, *end = begin + requested.size;
        int kept = 0;
        for (int i = 0; i < (int)result.moves.size; ++i)
            if (std::find(begin, end, result.moves[i].cell) != end)
                result.moves[kept++] = result.moves[i];
        result.moves.resize(kept);
    }
    return true;
}

} // 命名空间 mss::winrate
