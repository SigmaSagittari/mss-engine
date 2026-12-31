#include "algo/zini_engine/base/click_plans.h"

#include <bit>

#include "core/assert.h"
#include "core/datastructure/bit_mask.h"

namespace mss::zini {

// 返回从 first 起的第一个置位下标，耗尽时返回位数。
int ClickPlans::nextCell(const DynamicBitset &cells, int first) {
    if (first >= cells.size()) return cells.size();
    int index = first / 64;
    unsigned long long word = cells.word(index) & (~0ULL << (first % 64));
    while (!word) {
        if (++index == cells.wordCount()) return cells.size();
        word = cells.word(index);
    }
    return index * 64 + std::countr_zero(word);
}

// 取 mask 中最低的 count 个置位。
int ClickPlans::lowest(int mask, int count) {
    int rest = mask;
    for (int i = 0; i < count; ++i)
        rest &= rest - 1;
    return mask ^ rest;
}

// 升序枚举等势子集。将一面旗移到其上方首个空位，其余低位旗移回最低可用位。
int ClickPlans::nextSubset(int hidden, int flags) {
    const int available = hidden & ~flags & -(flags & -flags);
    if (!available) return -1;
    const int next = available & -available;
    const int lower = flags & (next - 1);
    return (flags ^ lower) | next | lowest(hidden, CountBits()(lower) - 1);
}

void ClickPlans::masks(span<const int> cells, const DynamicBitset &unopened, const DynamicBitset &flags, int &hidden, int &flagged) {
    hidden = flagged = 0;
    for (int i = 0; i < cells.size; ++i) {
        if (unopened.test(cells[i])) hidden |= 1 << i;
        if (flags.test(cells[i])) flagged |= 1 << i;
    }
}

Move ClickPlans::chordMove(int center, int target, int flagged) {
    const std::uint8_t add = target & ~flagged, remove = flagged & ~target;
    return {Move::Kind::Chord, center, add, remove};
}

ClickPlans::Plan ClickPlans::makeChord(int center, int target, int hidden, int flagged) {
    return {chordMove(center, target, flagged), (std::uint8_t)(hidden & ~target)};
}

ClickPlans::Plan ClickPlans::plan(const Neighbors &neighbors, const DynamicBitset &revealed, const DynamicBitset &flags,
                                  const Move &move) {
    if (move.kind == Move::Kind::Open) return open(move.cell);
    const span<const int> near = neighbors.adjacent(move.cell);
    int visible, flagged;
    masks(near, revealed, flags, visible, flagged);
    const int hidden = ((1 << near.size) - 1) & ~visible;
    const int target = (flagged | move.addFlags) & ~move.removeFlags;
    return {move, (std::uint8_t)(hidden & ~target)};
}

void ClickPlans::build(const Neighbors &neighbors, const probability::ObservedBoard::Result &board, Frontier &frontier) {
    frontier.hidden.resize(neighbors.cellCount());
    frontier.centers.resize(neighbors.cellCount());
    frontier.hidden.clear();
    frontier.centers.clear();
    for (int cell = 0; cell < neighbors.cellCount(); ++cell) {
        if (!probability::ObservedBoard().isNumber(board.cells[0][cell])) {
            frontier.hidden.set(cell);
            continue;
        }
        for (int near : neighbors.adjacent(cell))
            if (!probability::ObservedBoard().isNumber(board.cells[0][near])) {
                frontier.centers.set(cell);
                break;
            }
    }
}

ClickPlans::Plan ClickPlans::open(probability::ObservedBoard::CellId cell) { return {{Move::Kind::Open, cell, 0, 0}, 0}; }

ClickPlans::Plan ClickPlans::chord(const Neighbors &neighbors, const Frontier &frontier, const DynamicBitset &flags,
                                   probability::ObservedBoard::CellId center, std::uint8_t targetFlags) {
    assert_(0 <= center && center < frontier.centers.size() && frontier.centers.test(center), "双击中心不在前沿中");
    int hidden, flagged;
    masks(neighbors.adjacent(center), frontier.hidden, flags, hidden, flagged);
    assert_((targetFlags & ~hidden) == 0 && (hidden & ~targetFlags) != 0, "目标旗必须是未揭邻格的真子集");
    return makeChord(center, targetFlags, hidden, flagged);
}

ClickPlans::Enumeration::Enumeration(const Neighbors &neighbors, const Frontier &frontier,
                                     const probability::ObservedBoard::Result &board, const DynamicBitset &flags)
    : neighbors(neighbors), frontier(frontier), board(board), flags(flags), cell(0), targetFlags(-1), kind(Move::Kind::Open) {}

bool ClickPlans::Enumeration::next(Plan &plan) {
    if (kind == Move::Kind::Open) {
        cell = ClickPlans().nextCell(frontier.hidden, cell);
        if (cell < frontier.hidden.size()) {
            plan = ClickPlans().open(cell++);
            return true;
        }
        kind = Move::Kind::Chord;
        cell = 0;
    }
    for (;;) {
        if (targetFlags < 0) {
            cell = ClickPlans().nextCell(frontier.centers, cell);
            if (cell == frontier.centers.size()) return false;
        }
        int hidden, flagged;
        ClickPlans().masks(neighbors.adjacent(cell), frontier.hidden, flags, hidden, flagged);
        if (targetFlags < 0) {
            const int digit = probability::ObservedBoard().numberValue(board.cells[0][cell]);
            if (CountBits()(hidden) <= digit) {
                ++cell;
                continue;
            }
            targetFlags = ClickPlans().lowest(hidden, digit);
        }
        plan = ClickPlans().makeChord(cell, targetFlags, hidden, flagged);
        targetFlags = ClickPlans().nextSubset(hidden, targetFlags);
        if (targetFlags < 0) ++cell;
        return true;
    }
}

} // 命名空间 mss::zini
