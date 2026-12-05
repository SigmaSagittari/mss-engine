#include "algo/thrp_engine/basic/java_safeeff.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>

#include "core/algorithm/neighbors.h"
#include "core/compiler.h"
#include "core/datastructure/bit_mask.h"
#include "core/datastructure/span.h"

namespace mss {

struct JavaSafeEff::Workspace {
    using Cell = probability::ObservedBoard::CellState;
    using CellId = probability::ObservedBoard::CellId;

    struct Chord {
        CellId cell;
        int gain, exposed;
        std::uint8_t addFlags;

        bool preferred(const Chord &other) const {
            if (gain != other.gain) return gain > other.gain;
            if (exposed != other.exposed) return exposed > other.exposed;
            return cell < other.cell;
        }

        thrp::Move move() const { return {thrp::Move::Kind::Chord, cell, addFlags}; }
    };

    struct Candidate { CellId cell; unsigned int hash; int order; };

    vector<CellId> clears, witnesses;
    vector<Chord> chords;
    vector<char> nonzero;
    vector<int> exposure;
    vector<Candidate> nearMines;
    probability::ObservedBoard::Result marked, counted;
    Position::Pool adjusted;

    Workspace() : marked(0, 0, 0), counted(0, 0, 0) {}
};

MSS_NOINLINE JavaSafeEff::Workspace &JavaSafeEff::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

template <typename Apply>
void JavaSafeEff::determined(const Position::State &position, const probability::Probability::BoxResult &boxes,
                const Position::Pool &positions, long double target, Apply apply) {
    using CellId = probability::ObservedBoard::CellId;
    boxes.frontierCells(positions.probabilities, position.structure, [&](CellId cell, long double chance) {
        if (chance == target) apply(cell);
    });
    if (position.basic.unknownSum && boxes.tCellProbability == target) position.basic.tCells(apply);
}

int JavaSafeEff::mark(const Position::State &position, const Position::Pool &positions,
         const probability::Probability::BoxResult &boxes, probability::ObservedBoard::Result &marked, vector<probability::ObservedBoard::CellId> &witnesses) {
    using Cell = Workspace::Cell;
    using CellId = Workspace::CellId;
    const probability::ObservedBoard::Result &board = position.board;
    const int rows = board.cells.rows(), cols = board.cells.cols();
    marked.totalMines = board.totalMines;
    marked.cells.resize(rows, cols, Cell::Hidden);
    const span<Cell> digits{marked.cells[0], rows * cols};
    std::copy_n(board.cells[0], digits.size, digits.begin());
    int added = 0;
    witnesses.size = 0;
    const span<const probability::Basic::Mark> marks{position.basic.marks[0], digits.size};
    for (int cell = 0; cell < rows * cols; ++cell) {
        const Cell digit = digits[cell];
        if (digit > Cell::Num0 && probability::ObservedBoard().isNumber(digit)) witnesses.push_back(cell);
        else if (digit == Cell::Hidden && marks[cell] == probability::Basic::Mark::F) {
            digits[cell] = Cell::ForcedMine;
            ++added;
        }
    }
    determined(position, boxes, positions, 1.0L, [&](CellId cell) {
        if (digits[cell] != Cell::Hidden) return;
        digits[cell] = Cell::ForcedMine;
        ++added;
    });
    return added;
}

struct JavaSafeEff::Selection {
    using Cell = Workspace::Cell;
    using CellId = Workspace::CellId;
    using Chord = Workspace::Chord;
    const Grid<Cell> &digits;
    const DynamicBitset &flags;
    int rows, cols;

    bool covered(CellId cell) const { return digits[0][cell] == Cell::Hidden || digits[0][cell] == Cell::ForcedSafe; }

    template <typename Visit>
    void adjacent(CellId cell, Visit visit) const {
        forEachAdjacent(cell / cols, cell % cols, rows, cols, [&](int r, int c) { visit(r * cols + c); });
    }

    void findChords(const vector<CellId> &witnesses, vector<int> &exposure, vector<Chord> &chords) const;
    void nearbyClears(const Position::State &position, const Position::Pool &positions, const probability::Probability::BoxResult &boxes,
                      vector<char> &nonzero, vector<Workspace::Candidate> &nearMines) const;
    thrp::Move score(const Position::State &position, const Position::Pool &positions, const Position::ProbabilityResult &probability,
                   const vector<Chord> &chords, const vector<CellId> &clears, const vector<char> &nonzero,
                   const vector<Workspace::Candidate> &nearMines) const;
};

void JavaSafeEff::Selection::findChords(const vector<CellId> &witnesses, vector<int> &exposure, vector<Chord> &chords) const {
    chords.size = 0;
    if (!witnesses.size) return;
    exposure.resize(rows * cols);
    std::fill_n(exposure.data, exposure.size, -1);
    for (int i = 0; i < (int)witnesses.size; ++i) {
        const int cell = witnesses[i];
        int mines = 0, hidden = 0, index = 0;
        unsigned int needed = 0;
        bool wrong = false;
        adjacent(cell, [&](CellId next) {
            const bool mine = digits[0][next] == Cell::ForcedMine, paid = flags.test(next);
            mines += mine;
            hidden += covered(next);
            wrong |= paid && !mine;
            if (mine && !paid) needed |= 1U << index;
            ++index;
        });
        const int price = CountBits()(needed) + 1;
        if (wrong || mines != (int)digits[0][cell] || hidden < price) continue;
        int exposed = 0;
        adjacent(cell, [&](CellId mine) {
            if (digits[0][mine] != Cell::ForcedMine) return;
            adjacent(mine, [&](CellId next) {
                if (exposure[next] == cell || !covered(next)) return;
                exposure[next] = cell;
                ++exposed;
            });
        });
        chords.push_back({cell, hidden - price, exposed, (std::uint8_t)needed});
    }
}

void JavaSafeEff::Selection::nearbyClears(const Position::State &position, const Position::Pool &positions, const probability::Probability::BoxResult &boxes,
                             vector<char> &nonzero, vector<Workspace::Candidate> &nearMines) const {
    nonzero.resize(rows * cols);
    std::fill_n(nonzero.data, nonzero.size, 0);
    nearMines.size = 0;

    // 原版从已证实雷的邻格补入明安候选，并按 Location 在 HashMap 中的顺序比较。
    // 最后一行和最后一列的雷仍计入收益，只跳过这一轮候选收集。
    constexpr int dx[8] = {0, 1, 1, 1, 0, -1, -1, -1};
    constexpr int dy[8] = {-1, -1, 0, 1, 1, 1, 0, -1};
    unsigned int capacity = 16;
    for (int col = 0; col + 1 < cols; ++col) for (int row = 0; row + 1 < rows; ++row) {
        if (digits[0][row * cols + col] != Cell::ForcedMine) continue;
        for (int direction = 0; direction < 8; ++direction) {
            const int y = row + dy[direction], x = col + dx[direction];
            if (y < 0 || y >= rows || x < 0 || x >= cols) continue;
            const CellId cell = y * cols + x;
            if (nonzero[cell] || !covered(cell)) continue;
            nonzero[cell] = 1;
            const unsigned int location = 10000U * y + x, hash = location ^ (location >> 16);
            bool expand = 4 * (nearMines.size + 1) > 3 * capacity;
            if (!expand && capacity < 64 && nearMines.size >= 8) {
                int collisions = 0;
                for (int i = 0; i < (int)nearMines.size; ++i)
                    collisions += ((nearMines[i].hash ^ hash) & (capacity - 1)) == 0;
                expand = collisions >= 8;
            }
            if (expand) capacity *= 2;
            nearMines.push_back({cell, hash, (int)nearMines.size});
        }
    }
    if (nearMines.size > 1) std::sort(nearMines.data, nearMines.data + nearMines.size, [capacity](const Workspace::Candidate &a, const Workspace::Candidate &b) {
        const unsigned int left = a.hash & (capacity - 1), right = b.hash & (capacity - 1);
        return left == right ? a.order < b.order : left < right;
    });
    int kept = 0;
    for (int i = 0; i < (int)nearMines.size; ++i) {
        const CellId cell = nearMines[i].cell;
        if (!flags.test(cell) && probability::Probability().mineProbability(boxes, positions.probabilities, cell, position.board, position.basic, position.structure) == 0.0L)
            nearMines[kept++] = nearMines[i];
    }
    nearMines.size = kept;
}

thrp::Move JavaSafeEff::Selection::score(const Position::State &position, const Position::Pool &positions,
                         const Position::ProbabilityResult &probability, const vector<Chord> &chords,
                         const vector<CellId> &clears, const vector<char> &nonzero, const vector<Workspace::Candidate> &nearMines) const {
    const int chordCount = chords.size;
    int first = chordCount;
    for (int i = 0; i < chordCount; ++i)
        if (first == chordCount || chords[i].preferred(chords[first])) first = i;
    const int firstGain = first == chordCount ? 0 : chords[first].gain;
    thrp::Move selected;
    if (first != chordCount) selected = chords[first].move();

    const long double total = probability.totalWays;
    long double best = firstGain * total;
    CellId neutral = clears[0];
    bool hasNeutral = false;
    const int clearCount = clears.size, nearCount = nearMines.size;
    for (int clear = 0, near = 0; clear < clearCount || near < nearCount;) {
        const bool direct = clear < clearCount;
        const CellId cell = direct ? clears[clear++] : nearMines[near++].cell;
        if (direct && nonzero[cell]) continue;
        const int row = cell / cols, col = cell % cols;
        int digit = 0, reward = 0;
        bool neutralCandidate = !hasNeutral;
        adjacent(cell, [&](CellId next) {
            if (digits[0][next] == Cell::ForcedMine) {
                ++digit;
                reward -= !flags.test(next);
            } else if (covered(next)) {
                ++reward;
                neutralCandidate &= nonzero[next] != 0;
            }
        });
        if (neutralCandidate) {
            neutral = cell;
            hasNeutral = true;
        }
        reward -= digit != 0;
        if (reward <= firstGain) continue;
        probability::Observe::Result reading;
        Position().observe(position, probability, positions.probabilities, cell, reading);
        if (!digit) {
            // 原版将开零概率四舍五入到小数点后十位，再与 0.375 比较。
            if (reading.probability[0] < 0.37499999995L) continue;
            if (std::none_of(reading.probability + 1, reading.probability + 10, [](long double p) { return p != 0.0L; }))
                return {thrp::Move::Kind::Open, cell};
        }
        const long double matching = std::round(reading.probability[digit] * total);
        int prior = chordCount;
        long double gain = reward * matching;
        for (int j = 0; j < chordCount; ++j) {
            const Chord &chord = chords[j];
            const int r = chord.cell / cols, c = chord.cell % cols;
            if (std::abs(r - row) > 1 || std::abs(c - col) > 1) continue;
            int secondGain = -(digit != 0);
            forEachAdjacent(row, col, rows, cols, [&](int y, int x) {
                if (std::abs(r - y) <= 1 && std::abs(c - x) <= 1) return;
                const CellId next = y * cols + x;
                if (digits[0][next] == Cell::ForcedMine) secondGain -= !flags.test(next);
                else secondGain += covered(next);
            });
            const long double combined = chord.gain * total + secondGain * matching;
            if (combined > gain || (combined == gain && (prior == chordCount || chord.preferred(chords[prior])))) {
                prior = j;
                gain = combined;
            }
        }
        if (gain > best) {
            best = gain;
            selected = prior != chordCount ? chords[prior].move() : thrp::Move{thrp::Move::Kind::Open, cell};
        }
    }
    return selected.kind != thrp::Move::Kind::None ? selected : thrp::Move{thrp::Move::Kind::Open, neutral};
}

thrp::Move JavaSafeEff::analyze(const Position::State &position, const Position::Pool &positions,
                              const Position::ProbabilityResult &probability, const DynamicBitset &flags) {
    using Cell = Workspace::Cell;
    using CellId = Workspace::CellId;
    using Chord = Workspace::Chord;
    Workspace &workspace = getWorkspace();
    vector<CellId> &clears = workspace.clears;
    vector<char> &nonzero = workspace.nonzero;
    vector<int> &exposure = workspace.exposure;
    vector<Chord> &chords = workspace.chords;
    clears.size = 0;
    struct Unflagged {
        const DynamicBitset &flags;
        vector<CellId> &clears;
        void operator()(CellId cell) const {
            if (!flags.test(cell)) clears.push_back(cell);
        }
    } unflagged{flags, clears};
    position.basic.safeCells(unflagged);
    determined(position, probability.boxes, positions, 0.0L, unflagged);
    if (!clears.size) return {};

    probability::ObservedBoard::Result &marked = workspace.marked;
    vector<CellId> &witnesses = workspace.witnesses;
    const int extra = mark(position, positions, probability.boxes, marked, witnesses);
    const int rows = marked.cells.rows(), cols = marked.cells.cols();
    const Selection select{marked.cells, flags, rows, cols};
    select.findChords(witnesses, exposure, chords);
    vector<Workspace::Candidate> &nearMines = workspace.nearMines;
    select.nearbyClears(position, positions, probability.boxes, nonzero, nearMines);
    if (!extra) return select.score(position, positions, probability, chords, clears, nonzero, nearMines);

    // 原版确认新雷时立即更新余雷数，盖格数在下次扫描才更新。补足独立自由格复现试算。
    Position::Pool &storage = workspace.adjusted;
    storage.clear();
    probability::ObservedBoard::Result &counted = workspace.counted;
    counted.totalMines = marked.totalMines;
    counted.cells.resize(rows + 1 + (extra + cols - 1) / cols, cols, Cell::ForcedSafe);
    std::copy_n(marked.cells[0], rows * cols, counted.cells[0]);
    std::fill_n(counted.cells[rows + 1], extra, Cell::Hidden);
    Position::State padded = Position().analyze(counted, storage, position.config());
    const Position::ProbabilityResult adjusted = Position().analyzeProbability(padded, storage);
    const thrp::Move move = select.score(padded, storage, adjusted, chords, clears, nonzero, nearMines);
    storage.clear();
    return move;
}

} // 命名空间 mss
