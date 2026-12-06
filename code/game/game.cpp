#include "game/game.h"

#include <algorithm>

#include "core/algorithm/neighbors.h"
#include "core/algorithm/rng.h"
#include "core/compiler.h"

namespace mss {

struct Minefield::Workspace {
    vector<int> order;
};

MSS_NOINLINE Minefield::Workspace &Minefield::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

U128 Minefield::safeSeed(int count, int mines, U128 seed, int first) {
    if (mines == 0) return seed;
    Random candidates(seed.lo, seed.hi);
    for (;;) {
        Random random(seed.lo, seed.hi);
        int position = first;
        // 洗牌从后向前确定格子。只追踪首点，看它是否落在末尾的安全区。
        for (int i = count - 1; i >= mines; --i) {
            const int j = random.next() % (i + 1);
            if (j == position) return seed;
            if (i == position) position = j;
        }
        // 下一颗候选种子由独立推进的随机流给出，失败后无需跑完洗牌。
        seed = {candidates.next(), candidates.next()};
    }
}

void Minefield::generate(Grid<char> &layout, int mines, Random &random) {
    const int count = layout.rows() * layout.cols();
    Workspace &workspace = getWorkspace();
    vector<int> &order = workspace.order;
    order.resize(count);
    for (int i = 0; i < count; ++i) order[i] = i;
    for (int i = count - 1; i > 0; --i) {
        const int j = random.next() % (i + 1);
        std::swap(order[i], order[j]);
    }
    for (int i = 0; i < mines; ++i)
        layout[0][order[i]] = 1;
}

struct Game::Workspace {
    vector<probability::ObservedBoard::CellId> safe;
    vector<probability::ObservedBoard::Delta::Change> changes;
    vector<probability::ObservedBoard::CellId> zeros;
    DynamicBitset visited;
};

MSS_NOINLINE Game::Workspace &Game::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

Game::Game(int rows, int cols, int mines, U128 seed, const Position::Config &config)
    : mines_(rows, cols, 0), firstCandidate_(seed), generated_(false), state_(State::Running), clicks_(0),
      position_(Position().analyze(probability::ObservedBoard::Result(rows, cols, mines), positions_, config)) {
    flags_.resize(rows * cols);
}

Game::Game(const Grid<char> &mines, const probability::ObservedBoard::Result &board, const Position::Config &config)
    : mines_(mines), firstCandidate_(), generated_(true), state_(State::Running), clicks_(0),
      position_(Position().analyze(board, positions_, config)) {
    flags_.resize(board.cells.rows() * board.cells.cols());
    if (position_.remainingSafe() == 0) state_ = State::Won;
}

void Game::reset(U128 seed) {
    position_.board.cells.fill(probability::ObservedBoard::CellState::Hidden);
    mines_.fill(0);
    firstCandidate_ = seed;
    resetPosition(false);
}

void Game::reset(const Grid<char> &mines, const probability::ObservedBoard::Result &board) {
    mines_ = mines;
    position_.board = board;
    firstCandidate_ = {};
    resetPosition(true);
}

void Game::resetPosition(bool generated) {
    Position().rebuild(position_, positions_);
    generated_ = generated;
    state_ = generated && position_.remainingSafe() == 0 ? State::Won : State::Running;
    flags_.resize(0);
    flags_.resize(mines_.rows() * mines_.cols());
    clicks_ = 0;
}

Game::State Game::state() const { return state_; }
Position::State &Game::position() { return position_; }
const Position::State &Game::position() const { return position_; }
Position::Pool &Game::positions() { return positions_; }
const DynamicBitset &Game::flags() const { return flags_; }
int Game::clicks() const { return clicks_; }

U128 Game::generate(int first) {
    const int totalMines = position_.board.totalMines;
    Minefield minefield;
    const U128 seed = minefield.safeSeed(mines_.rows() * mines_.cols(), totalMines, firstCandidate_, first);
    Random random(seed.lo, seed.hi);
    minefield.generate(mines_, totalMines, random);
    generated_ = true;
    return seed;
}

int Game::play(int x, int y) {
    const probability::ObservedBoard::CellId cell = position_.board.id(y, x);
    const int before = clicks_;
    play(&cell, 1);
    const probability::ObservedBoard::CellState observed = position_.board.cells[y][x];
    if (probability::ObservedBoard().isNumber(observed)) return probability::ObservedBoard().numberValue(observed);
    return clicks_ != before ? 9 : -1;
}

void Game::play(const probability::ObservedBoard::CellId *cells, int count) {
    reveal(cells, count, false);
}

void Game::reveal(const probability::ObservedBoard::CellId *cells, int count, bool chordClick) {
    using Cell = probability::ObservedBoard::CellState;
    using CellId = probability::ObservedBoard::CellId;
    Workspace &workspace = getWorkspace();
    vector<probability::ObservedBoard::Delta::Change> &changes = workspace.changes;
    vector<CellId> &zeros = workspace.zeros;
    DynamicBitset &visited = workspace.visited;
    const probability::ObservedBoard::Result &board = position_.board;
    const int rows = board.cells.rows(), cols = board.cells.cols();
    changes.resize(0);
    zeros.resize(0);
    visited.resize(0);
    visited.resize(rows * cols);
    const std::size_t remaining = position_.remainingSafe();
    auto add = [&](CellId cell, Cell previous, int value) {
        visited.set(cell);
        changes.push_back({cell, previous, (Cell)value});
        if (value == 0) zeros.push_back(cell);
    };
    int attempts = 0;
    for (int i = 0; i < count && state_ == State::Running; ++i) {
        const CellId cell = cells[i];
        const Cell previous = board.cells[0][cell];
        if (probability::ObservedBoard().isNumber(previous) || flags_.test(cell) || visited.test(cell)) continue;
        if (!generated_) generate(cell);
        ++attempts;
        const auto [row, col] = board.pos(cell);
        const int value = number(col, row);
        if (value == 9) {
            state_ = State::Lost;
            break;
        }
        const std::size_t firstZero = zeros.size;
        add(cell, previous, value);
        for (std::size_t j = firstZero; j < zeros.size; ++j) {
            const auto [y, x] = board.pos(zeros[j]);
            forEachAdjacent(y, x, rows, cols, [&](int nearRow, int nearCol) {
                const CellId near = board.id(nearRow, nearCol);
                const Cell observed = board.cells[nearRow][nearCol];
                if (flags_.test(near) || visited.test(near) || probability::ObservedBoard().isNumber(observed)) return;
                add(near, observed, number(nearCol, nearRow));
            });
        }
        if (changes.size == remaining) state_ = State::Won;
    }
    Position().update(position_, changes, positions_);
    clicks_ += chordClick ? (attempts != 0) : attempts;
}

bool Game::flag(probability::ObservedBoard::CellId cell) {
    if (state_ != State::Running || flags_.test(cell) || probability::ObservedBoard().isNumber(position_.board.cells[0][cell])) return false;
    flags_.set(cell);
    ++clicks_;
    return true;
}

bool Game::unflag(probability::ObservedBoard::CellId cell) {
    if (state_ != State::Running || !flags_.test(cell)) return false;
    flags_.reset(cell);
    ++clicks_;
    return true;
}

bool Game::chord(probability::ObservedBoard::CellId cell) {
    if (state_ != State::Running) return false;
    const probability::ObservedBoard::Result &board = position_.board;
    const auto [row, col] = board.pos(cell);
    const probability::ObservedBoard::CellState observed = board.cells[row][col];
    if (!probability::ObservedBoard().isNumber(observed)) return false;
    // 危险：只有收集到的 count 个相邻格会传给 reveal。
    probability::ObservedBoard::CellId cells[8];
    int count = 0, flagged = 0;
    forEachAdjacent(row, col, board.cells.rows(), board.cells.cols(), [&](int y, int x) {
        const probability::ObservedBoard::CellId near = board.id(y, x);
        if (flags_.test(near)) ++flagged;
        else if (!probability::ObservedBoard().isNumber(board.cells[y][x])) cells[count++] = near;
    });
    if (count == 0 || flagged != probability::ObservedBoard().numberValue(observed)) return false;
    reveal(cells, count, true);
    return true;
}

int Game::number(int x, int y) const {
    if (mines_[y][x])
        return 9;

    int number = 0;
    forEachAdjacent(y, x, mines_.rows(), mines_.cols(), [&](int row, int col) { number += mines_[row][col]; });
    return number;
}

void Game::playUntilNoSafe() {
    Workspace &workspace = getWorkspace();
    vector<probability::ObservedBoard::CellId> &safe = workspace.safe;
    while (state_ == State::Running) {
        safe.resize(0);
        auto collect = [&](probability::ObservedBoard::CellId cell) { if (!flags_.test(cell)) safe.push_back(cell); };
        position_.basic.safeCells(collect);
        if (safe.size == 0) {
            const probability::Probability::Pool &probabilities = positions_.probabilities;
            const Position::ProbabilityResult probability = Position().analyzeProbability(position_, positions_);
            probability.boxes.frontierCells(probabilities, position_.structure, [&](probability::ObservedBoard::CellId cell, long double mine) {
                if (mine == 0.0L) collect(cell);
            });
            if (position_.basic.unknownSum != 0 && probability.boxes.tCellProbability == 0.0L) position_.basic.tCells(collect);
            if (safe.size == 0) return;
        }
        play(safe.data, (int)safe.size);
    }
}

} // 命名空间 mss
