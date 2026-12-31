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

Game::Game(int rows, int cols, int mines, U128 seed)
    : recording_(false), mines_(rows, cols, 0), firstCandidate_(seed), generated_(false), state_(State::Running),
      position_(Position().analyze(probability::ObservedBoard::Result(rows, cols, mines), positions_)) {}

Game::Game(const Grid<char> &mines)
    : Game(mines, probability::ObservedBoard::Result(mines.rows(), mines.cols(),
                (int)std::count(mines[0], mines[0] + mines.rows() * mines.cols(), 1))) {}

Game::Game(const Grid<char> &mines, const probability::ObservedBoard::Result &board)
    : recording_(false), mines_(mines), firstCandidate_(), generated_(true), state_(State::Running),
      position_(Position().analyze(board, positions_)) {
    if (position_.remainingSafe() == 0) state_ = State::Won;
}

Game::Game(const Grid<char> &mines, const probability::ObservedBoard::Result &board, const DynamicBitset &flags,
           const DynamicBitset &usedFlags, int opens)
    : Game(mines, board) {
    position_.flags = flags;
    position_.usedFlags = usedFlags;
    position_.opens = opens;
}

void Game::resetClicks(int cells) {
    position_.flags.resize(0);
    position_.flags.resize(cells);
    position_.usedFlags.resize(0);
    position_.usedFlags.resize(cells);
    position_.opens = 0;
}

void Game::reset(U128 seed) {
    position_.board.cells.fill(probability::ObservedBoard::CellState::Hidden);
    mines_.fill(0);
    firstCandidate_ = seed;
    resetPosition(false);
    resetClicks(mines_.rows() * mines_.cols());
}

void Game::reset(const Grid<char> &mines, const probability::ObservedBoard::Result &board) {
    resetClicks(mines.rows() * mines.cols());
    reset(mines, board, position_.flags, position_.usedFlags, 0);
}

void Game::reset(const Grid<char> &mines, const probability::ObservedBoard::Result &board, const DynamicBitset &flags,
                 const DynamicBitset &usedFlags, int opens) {
    position_.flags = flags;
    position_.usedFlags = usedFlags;
    position_.opens = opens;
    mines_ = mines;
    position_.board = board;
    firstCandidate_ = {};
    resetPosition(true);
}

void Game::resetPosition(bool generated) {
    actions_.clear();
    newlyUsed_.clear();
    revealed_.clear();
    position_.confirmedMines.clear();
    Position().rebuild(position_, positions_);
    generated_ = generated;
    state_ = generated && position_.remainingSafe() == 0 ? State::Won : State::Running;
}

Game::State Game::state() const { return state_; }
Position::State &Game::position() { return position_; }
const Position::State &Game::position() const { return position_; }
Position::Pool &Game::positions() { return positions_; }
const DynamicBitset &Game::flags() const { return position_.flags; }
int Game::clicks() const { return position_.clicks(); }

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
    const int before = position_.opens;
    play(&cell, 1);
    const probability::ObservedBoard::CellState observed = position_.board.cells[y][x];
    if (probability::ObservedBoard().isNumber(observed)) return probability::ObservedBoard().numberValue(observed);
    return position_.opens != before ? 9 : -1;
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
    changes.clear();
    zeros.clear();
    visited.resize(0);
    visited.resize(rows * cols);
    const mss::size_t remaining = position_.remainingSafe();
    auto add = [&](CellId cell, Cell previous, int value) {
        if (recording_) revealed_.push_back({cell, previous, position_.flags.test(cell)});
        position_.flags.reset(cell);
        visited.set(cell);
        changes.push_back({cell, previous, (Cell)value});
        if (value == 0) zeros.push_back(cell);
    };
    int attempts = 0;
    for (int i = 0; i < count && state_ == State::Running; ++i) {
        const CellId cell = cells[i];
        const Cell previous = board.cells[0][cell];
        if (probability::ObservedBoard().isNumber(previous) || position_.flags.test(cell) || visited.test(cell)) continue;
        if (recording_ && (!chordClick || attempts == 0))
            actions_.push_back({revealed_.size, (int)position_.confirmedMines.size, -1, generated_, 0});
        if (!generated_) generate(cell);
        ++attempts;
        const auto [row, col] = board.pos(cell);
        const int value = number(col, row);
        if (value == 9) {
            state_ = State::Lost;
            break;
        }
        const mss::size_t firstZero = zeros.size;
        add(cell, previous, value);
        for (mss::size_t j = firstZero; j < zeros.size; ++j) {
            const auto [y, x] = board.pos(zeros[j]);
            forEachAdjacent(y, x, rows, cols, [&](int nearRow, int nearCol) {
                const CellId near = board.id(nearRow, nearCol);
                const Cell observed = board.cells[nearRow][nearCol];
                if (visited.test(near) || probability::ObservedBoard().isNumber(observed)) return;
                add(near, observed, number(nearCol, nearRow));
            });
        }
        if (changes.size == remaining) state_ = State::Won;
    }
    Position().update(position_, changes);
    position_.opens += chordClick ? (attempts != 0) : attempts;
}

bool Game::flag(probability::ObservedBoard::CellId cell) {
    if (state_ != State::Running || position_.flags.test(cell) || probability::ObservedBoard().isNumber(position_.board.cells[0][cell])) return false;
    if (recording_) actions_.push_back({revealed_.size, 0, cell, generated_, 0});
    position_.flags.set(cell);
    return true;
}

bool Game::unflag(probability::ObservedBoard::CellId cell) {
    if (state_ != State::Running || !position_.flags.test(cell)) return false;
    if (recording_) actions_.push_back({revealed_.size, 0, cell, generated_, 0});
    position_.flags.reset(cell);
    return true;
}

bool Game::chord(probability::ObservedBoard::CellId cell) {
    if (state_ != State::Running) return false;
    const probability::ObservedBoard::Result &board = position_.board;
    const auto [row, col] = board.pos(cell);
    const probability::ObservedBoard::CellState observed = board.cells[row][col];
    if (!probability::ObservedBoard().isNumber(observed)) return false;
    // 危险：只读取已收集的邻格。双击合法后才写入首次使用的旗位。
    probability::ObservedBoard::CellId cells[8], fresh[8];
    int count = 0, flagged = 0, added = 0;
    bool mine = false;
    forEachAdjacent(row, col, board.cells.rows(), board.cells.cols(), [&](int y, int x) {
        const probability::ObservedBoard::CellId near = board.id(y, x);
        if (position_.flags.test(near)) {
            ++flagged;
            if (!position_.usedFlags.test(near)) fresh[added++] = near;
        } else if (!probability::ObservedBoard().isNumber(board.cells[y][x])) {
            cells[count++] = near;
            if (mines_[y][x]) mine = true;
        }
    });
    if (count == 0 || flagged != probability::ObservedBoard().numberValue(observed)) return false;
    if (mine) {
        if (recording_)
            actions_.push_back({revealed_.size, (int)position_.confirmedMines.size, -1, generated_, (unsigned char)added});
        state_ = State::Lost;
        ++position_.opens;
    } else {
        reveal(cells, count, true);
        if (recording_) actions_[actions_.size - 1].newFlags = (unsigned char)added;
    }
    for (int i = 0; i < added; ++i) {
        position_.usedFlags.set(fresh[i]);
        if (recording_) newlyUsed_.push_back(fresh[i]);
    }
    return true;
}

void Game::enableUndo() { recording_ = true; }

bool Game::undo() {
    if (actions_.size == 0) return false;
    const Action action = actions_[--actions_.size];
    if (action.flagCell >= 0) {
        if (position_.flags.test(action.flagCell)) position_.flags.reset(action.flagCell);
        else position_.flags.set(action.flagCell);
    } else {
        for (int i = 0; i < action.newFlags; ++i)
            position_.usedFlags.reset(newlyUsed_[--newlyUsed_.size]);
        --position_.opens;
        if (revealed_.size != action.firstChange) {
            while (revealed_.size > action.firstChange) {
                const Revealed &change = revealed_[--revealed_.size];
                position_.board.cells[0][change.cell] = change.previous;
                if (change.flagged) position_.flags.set(change.cell);
            }
            // 一次批量揭格记录多步操作，期间不会插入分析。只回退该步以后写入的推论。
            vector<probability::ObservedBoard::CellId> &confirmed = position_.confirmedMines;
            while (confirmed.size > action.confirmed)
                position_.board.cells[0][confirmed[--confirmed.size]] = probability::ObservedBoard::CellState::Hidden;
            Position().rebuild(position_, positions_);
        }
        if (!action.generated) {
            generated_ = false;
            mines_.fill(0);
        }
    }
    state_ = State::Running;
    return true;
}

bool Game::generated() const { return generated_; }

const Grid<char> &Game::mines() const {
    assert_(generated_, "读取雷图前须已布雷");
    return mines_;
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
        safe.clear();
        auto collect = [&](probability::ObservedBoard::CellId cell) { if (!position_.flags.test(cell)) safe.push_back(cell); };
        position_.basic.safeCells(collect);
        if (safe.size == 0) {
            const probability::Probability::Pool &probabilities = positions_.probabilities;
            const Position::ProbabilityResult probability = Position().analyzeProbability(position_, positions_);
            if (Cancellation::Check().cancelled()) return;
            Position().safeCells(position_, probability, probabilities, collect);
            if (safe.size == 0) return;
        }
        play(safe.data, (int)safe.size);
    }
}

} // 命名空间 mss
