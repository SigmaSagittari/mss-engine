#include "algo/thrp_engine/basic/java_safeeff.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

#include "core/algorithm/neighbors.h"
#include "core/compiler.h"

namespace mss {

struct JavaSafeEff::Chord {
    CellId cell;
    int gain;
    int price;
    int exposed;
    int order;
};

struct JavaSafeEff::Workspace {
    struct Candidate {
        CellId cell;
        std::uint32_t hash;
        int order;
    };
    vector<CellId> clears;
    vector<CellId> witnesses;
    vector<int> exposure;
    vector<Chord> chords;
    vector<char> nonzero;
    vector<Candidate> nearMines;
    vector<CellId> candidates;

    ObservedBoard::Result marked;
    ObservedBoard::Result counted;
    Combination::Pool combinations;
    Position::Pool adjusted;

    Workspace() : marked(0, 0, 0), counted(0, 0, 0), adjusted(combinations) {}
};

MSS_NOINLINE JavaSafeEff::Workspace &JavaSafeEff::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

void JavaSafeEff::findChords(const ObservedBoard::Result &board, const DynamicBitset &flags, const vector<CellId> &witnesses, vector<Chord> &chords) {
    using Cell = ObservedBoard::CellState;
    Workspace &workspace = getWorkspace();
    const int rows = board.cells.rows(), cols = board.cells.cols(), size = rows * cols;
    const Cell *cells = board.cells[0];
    vector<int> &exposure = workspace.exposure;
    exposure.resize(size);
    std::fill_n(exposure.data, size, 0);
    chords.resize(0);
    for (int i = 0; i < (int)witnesses.size; ++i) {
        const CellId cell = witnesses[i];
        const int digit = (int)cells[cell];
        const auto [row, col] = board.pos(cell);
        int mines = 0, paidFlags = 0, hidden = 0;
        bool wrongFlag = false;
        forEachAdjacent(row, col, rows, cols, [&](int y, int x) {
            const Cell state = board.cells[y][x];
            const bool flagged = flags.test(board.id(y, x));
            mines += state == Cell::ForcedMine;
            hidden += state == Cell::Hidden || state == Cell::ForcedSafe;
            paidFlags += flagged && state == Cell::ForcedMine;
            wrongFlag |= flagged && state != Cell::ForcedMine;
        });
        const int price = digit - paidFlags + (digit != 0);
        if (wrongFlag || mines != digit || hidden == 0 || hidden < price) continue;

        int exposed = 0;
        forEachAdjacent(row, col, rows, cols, [&](int y, int x) {
            if (board.cells[y][x] != Cell::ForcedMine) return;
            forEachAdjacent(y, x, rows, cols, [&](int nearRow, int nearCol) {
                const CellId neighbor = board.id(nearRow, nearCol);
                if (exposure[neighbor] == i + 1 || (cells[neighbor] != Cell::Hidden && cells[neighbor] != Cell::ForcedSafe)) return;
                exposure[neighbor] = i + 1;
                ++exposed;
            });
        });
        chords.push_back({cell, hidden - price, price, exposed, i});
    }
    if (chords.size > 1) std::sort(chords.data, chords.data + chords.size, [](const Chord &left, const Chord &right) {
        if (left.gain != right.gain) return left.gain > right.gain;
        if (left.exposed != right.exposed) return left.exposed > right.exposed;
        return left.order < right.order;
    });
}

void JavaSafeEff::orderClears(const ObservedBoard::Result &marked, const Position::State &position, const Position::Pool &positions,
                              const Position::ProbabilityResult &probability, const DynamicBitset &flags,
                              const vector<CellId> &clears, vector<char> &nonzero, vector<CellId> &candidates) {
    using Cell = ObservedBoard::CellState;
    Workspace &workspace = getWorkspace();
    const int rows = marked.cells.rows(), cols = marked.cells.cols(), size = rows * cols;
    vector<Workspace::Candidate> &nearMines = workspace.nearMines;
    nonzero.resize(size);
    nearMines.resize(0);
    candidates.resize(0);
    for (int i = 0; i < size; ++i) nonzero[i] = 0;

    // 原版从已证实雷的邻格补入明安候选，并按 Location 在 HashMap 中的顺序比较。
    // 最后一行和最后一列的雷仍计入收益，只跳过这一轮候选收集。
    constexpr int dx[8] = {0, 1, 1, 1, 0, -1, -1, -1};
    constexpr int dy[8] = {-1, -1, 0, 1, 1, 1, 0, -1};
    std::uint32_t capacity = 16;
    for (int col = 0; col + 1 < cols; ++col) for (int row = 0; row + 1 < rows; ++row) {
        if (marked.cells[row][col] != Cell::ForcedMine) continue;
        for (int direction = 0; direction < 8; ++direction) {
            const int y = row + dy[direction], x = col + dx[direction];
            if (y < 0 || y >= rows || x < 0 || x >= cols) continue;
            const CellId cell = marked.id(y, x);
            if (nonzero[cell] || (marked.cells[y][x] != Cell::Hidden && marked.cells[y][x] != Cell::ForcedSafe)) continue;
            nonzero[cell] = 1;
            const std::uint32_t location = 10000U * y + x;
            const std::uint32_t hash = location ^ (location >> 16);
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
    for (int i = 0; i < (int)clears.size; ++i) {
        if (!nonzero[clears[i]]) candidates.push_back(clears[i]);
    }
    if (nearMines.size > 1) std::sort(nearMines.data, nearMines.data + nearMines.size, [capacity](const Workspace::Candidate &left, const Workspace::Candidate &right) {
        const std::uint32_t a = left.hash & (capacity - 1), b = right.hash & (capacity - 1);
        return a != b ? a < b : left.order < right.order;
    });
    for (int i = 0; i < (int)nearMines.size; ++i) {
        const CellId cell = nearMines[i].cell;
        if (flags.test(cell)) continue;
        const long double mine = Probability().mineProbability(probability.boxes, positions.probabilities, cell, position.board, position.basic, position.structure);
        if (mine == 0.0L) candidates.push_back(cell);
    }
}

int JavaSafeEff::secondGain(const ObservedBoard::Result &board, const DynamicBitset &flags, CellId first, CellId second, bool secondChordClick) {
    using Cell = ObservedBoard::CellState;
    const int rows = board.cells.rows(), cols = board.cells.cols();
    const auto [firstRow, firstCol] = board.pos(first);
    const auto [row, col] = board.pos(second);
    int gain = -secondChordClick;
    forEachAdjacent(row, col, rows, cols, [&](int y, int x) {
        if (std::abs(y - firstRow) <= 1 && std::abs(x - firstCol) <= 1) return;
        const Cell state = board.cells[y][x];
        if (state == Cell::ForcedMine) gain -= !flags.test(board.id(y, x));
        else gain += state == Cell::Hidden || state == Cell::ForcedSafe;
    });
    return gain;
}

JavaSafeEff::Move JavaSafeEff::score(const ObservedBoard::Result &board, const DynamicBitset &flags, const Position::State &counted,
                            const Position::Pool &positions, const Position::ProbabilityResult &probability, CellId firstClear,
                            const vector<Chord> &chords, const vector<char> &nonzero, const vector<CellId> &candidates) {
    using Cell = ObservedBoard::CellState;
    const int rows = board.cells.rows(), cols = board.cells.cols();
    const int firstGain = chords.size != 0 ? chords[0].gain : 0;
    Move selected(Move::Kind::Open, firstClear);
    bool selectedScored = false;
    if (chords.size != 0 && (firstGain > 0 || chords[0].price > 0)) {
        selected = Move(Move::Kind::Chord, chords[0].cell);
        selectedScored = true;
    }
    const long double total = probability.totalWays;
    long double best = firstGain * total;
    CellId neutral = firstClear;
    bool hasNeutral = false;
    for (int i = 0; i < (int)candidates.size; ++i) {
        const CellId cell = candidates[i];
        const auto [row, col] = board.pos(cell);
        int digit = 0, paidFlags = 0, hidden = 0;
        bool neutralCandidate = !hasNeutral;
        forEachAdjacent(row, col, rows, cols, [&](int y, int x) {
            const Cell state = board.cells[y][x];
            const bool covered = state == Cell::Hidden || state == Cell::ForcedSafe;
            digit += state == Cell::ForcedMine;
            hidden += covered;
            paidFlags += state == Cell::ForcedMine && flags.test(board.id(y, x));
            if (neutralCandidate && covered && !nonzero[board.id(y, x)]) neutralCandidate = false;
        });
        if (neutralCandidate) {
            neutral = cell;
            hasNeutral = true;
        }
        const int reward = hidden - digit + paidFlags - (digit != 0);
        if (reward <= firstGain) continue;
        Observe::Result reading;
        Position().observe(counted, probability, positions.probabilities, cell, reading);
        if (digit == 0) {
            // 原版将开零概率四舍五入到小数点后十位，再与 0.375 比较。
            if (reading.probability[0] < 0.37499999995L) continue;
            if (std::none_of(reading.probability + 1, reading.probability + 10, [](long double p) { return p != 0.0L; }))
                return Move(Move::Kind::Open, cell);
        }
        const long double matching = std::round(reading.probability[digit] * total);
        Move candidate(Move::Kind::Open, cell);
        long double gain = reward * matching;
        for (int j = 0; j < (int)chords.size; ++j) {
            const Chord &chord = chords[j];
            const auto [y, x] = board.pos(chord.cell);
            if (std::abs(y - row) > 1 || std::abs(x - col) > 1) continue;
            const long double combined = chord.gain * total + secondGain(board, flags, chord.cell, cell, digit != 0) * matching;
            if (combined > gain || (combined == gain && candidate.kind == Move::Kind::Open)) {
                candidate = Move(Move::Kind::Chord, chord.cell);
                gain = combined;
            }
        }
        if (gain > best) {
            best = gain;
            selected = candidate;
            selectedScored = true;
        }
    }
    return selectedScored ? selected : Move(Move::Kind::Open, neutral);
}

JavaSafeEff::Move JavaSafeEff::chord(const ObservedBoard::Result &board, const DynamicBitset &flags, CellId cell) {
    const auto [row, col] = board.pos(cell);
    unsigned char addFlags = 0;
    int index = 0;
    forEachAdjacent(row, col, board.cells.rows(), board.cells.cols(), [&](int y, int x) {
        const CellId neighbor = board.id(y, x);
        if (board.cells[y][x] == ObservedBoard::CellState::ForcedMine && !flags.test(neighbor)) addFlags |= 1 << index;
        ++index;
    });
    return Move(Move::Kind::Chord, cell, addFlags);
}

JavaSafeEff::Move JavaSafeEff::analyze(const Position::State &position, const Position::Pool &positions,
                              const Position::ProbabilityResult &probability, const DynamicBitset &flags) {
    using Cell = ObservedBoard::CellState;
    Workspace &workspace = getWorkspace();
    vector<CellId> &clears = workspace.clears;
    clears.resize(0);
    auto addClear = [&](CellId cell) {
        if (!flags.test(cell)) clears.push_back(cell);
    };
    position.basic.safeCells(addClear);
    probability.boxes.frontierCells(positions.probabilities, position.structure, [&](CellId cell, long double mine) {
        if (mine == 0.0L) addClear(cell);
    });
    if (position.basic.unknownSum != 0 && probability.boxes.tCellProbability == 0.0L)
        position.basic.tCells(addClear);
    if (clears.size == 0) return {};

    const ObservedBoard::Result &board = position.board;
    const int rows = board.cells.rows(), cols = board.cells.cols(), size = rows * cols;
    ObservedBoard::Result &marked = workspace.marked;
    marked.totalMines = board.totalMines;
    marked.cells.resize(rows, cols, Cell::Hidden);
    std::copy_n(board.cells[0], size, marked.cells[0]);

    vector<CellId> &witnesses = workspace.witnesses;
    witnesses.resize(0);
    int extra = 0;
    for (int cell = 0; cell < size; ++cell) {
        const Cell visible = marked.cells[0][cell];
        if (visible != Cell::Num0 && ObservedBoard().isNumber(visible)) witnesses.push_back(cell);
        if (visible == Cell::Hidden && position.basic.marks[0][cell] == Basic::Mark::F) {
            marked.cells[0][cell] = Cell::ForcedMine;
            ++extra;
        }
    }
    probability.boxes.frontierCells(positions.probabilities, position.structure, [&](CellId cell, long double mine) {
        if (mine == 1.0L && marked.cells[0][cell] == Cell::Hidden) {
            marked.cells[0][cell] = Cell::ForcedMine;
            ++extra;
        }
    });
    if (position.basic.unknownSum != 0 && probability.boxes.tCellProbability == 1.0L) {
        position.basic.tCells([&](CellId cell) {
            if (marked.cells[0][cell] == Cell::Hidden) {
                marked.cells[0][cell] = Cell::ForcedMine;
                ++extra;
            }
        });
    }

    vector<Chord> &chords = workspace.chords;
    vector<char> &nonzero = workspace.nonzero;
    vector<CellId> &candidates = workspace.candidates;
    findChords(marked, flags, witnesses, chords);
    orderClears(marked, position, positions, probability, flags, clears, nonzero, candidates);

    Move move(Move::Kind::Open, clears[0]);
    if (extra > 0) {
        // 原版确认新雷后，余雷数立刻减少，未揭格数到下次扫描才减少。
        // 试算时补同样数量的独立自由格，保证整盘摆法数与原版同口径。
        Position::Pool &storage = workspace.adjusted;
        storage.clear();
        ObservedBoard::Result &counted = workspace.counted;
        counted.totalMines = marked.totalMines;
        counted.cells.resize(rows + 1 + (extra + cols - 1) / cols, cols, Cell::ForcedSafe);
        std::copy_n(marked.cells[0], size, counted.cells[0]);
        std::fill_n(counted.cells[rows + 1], extra, Cell::Hidden);
        Position::State padded = Position().analyze(counted, storage, position.config());
        const Position::ProbabilityResult adjusted = Position().analyzeProbability(padded, storage);
        move = score(marked, flags, padded, storage, adjusted, clears[0], chords, nonzero, candidates);
        storage.clear();
    } else {
        move = score(marked, flags, position, positions, probability, clears[0], chords, nonzero, candidates);
    }
    if (move.kind == Move::Kind::Chord) move = chord(marked, flags, move.cell);
    return move;
}

} // 命名空间 mss
