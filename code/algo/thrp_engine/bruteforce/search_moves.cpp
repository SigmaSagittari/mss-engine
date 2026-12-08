#include "algo/thrp_engine/bruteforce/search_moves.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <limits>

#include "algo/thrp_engine/move_proof/move_proof.h"
#include "core/compiler.h"

namespace mss::thrp {

template <int Words>
void SearchMoves::KnownLayout<Words>::assign(const Board::Geometry<Words> &geometry, const Cells<Words> &mineCells) {
    const vector<Cells<Words>> &adjacent = geometry.adjacent();
    mines = mineCells;
    zeros = {};
    for (int cell = 0; cell < geometry.board.cells; ++cell) {
        const int digit = mines.test(cell) ? mineDigit : (mines & adjacent[cell]).popcount();
        digits[cell] = digit;
        if (!digit) zeros.set(cell);
    }
}

template <int Words> struct SearchMoves::Target {
    Cells<Words> flags, cells;

    bool safe(const Cells<Words> &mines, const Cells<Words> &chord) const {
        return !(cells & mines).any() && (chord & mines) == (chord & flags);
    }

    Target(const Board::Geometry<Words> &geometry, const Step &move, const BoardState<Words> &boardState);
};

template <int Words> struct SearchMoves::Workspace {
    struct Footprint {
        int base;
        Cells<Words> opens, flags;
        bool removed;
    };
    vector<Footprint> footprints;
    vector<int> reordered;
};

template <int Words> MSS_NOINLINE SearchMoves::Workspace<Words> &SearchMoves::getWorkspace() {
    static thread_local Workspace<Words> workspace;
    return workspace;
}

template <int Words>
SearchMoves::Target<Words>::Target(const Board::Geometry<Words> &geometry, const Step &move, const BoardState<Words> &boardState)
    : flags(boardState.flags) {
    if (move.kind == Move::Kind::Unflag) flags.reset(move.cell);
    else if (move.kind == Move::Kind::Open) cells.set(move.cell);
    else if (move.kind == Move::Kind::Chord) {
        const Board::Neighbors &neighbors = geometry.board.neighbors()[move.cell];
        for (unsigned int mask = move.addFlags; mask; mask &= mask - 1) flags.set(neighbors.cells[std::countr_zero(mask)]);
        for (unsigned int mask = move.removeFlags; mask; mask &= mask - 1) flags.reset(neighbors.cells[std::countr_zero(mask)]);
        cells = geometry.adjacent()[move.cell] & ~(boardState.revealed | flags);
        if (move.openBeforeChord) cells.set(move.cell);
    }
}

template <int Words> struct SearchMoves::Generation {
    const Board::Geometry<Words> &geometry;
    const BoardState<Words> &boardState;
    const vector<KnownLayout<Words>> &boards;
    const vector<int> &layouts;
    vector<Step> &moves;

    void run(Stage stage);
    void appendChords(int cell, Stage stage, bool openBeforeChord = false);
    void removeDominated();
    void postponeChords();
};

template <int Words>
void SearchMoves::Generation<Words>::removeDominated() {
    const vector<Cells<Words>> &adjacent = geometry.adjacent();
    // 基础点击以外只比较多插的旗和仍须单开的格。相同代价与覆盖保留较早生成的一手。
    Workspace<Words> &workspace = SearchMoves().getWorkspace<Words>();
    vector<typename Workspace<Words>::Footprint> &footprints = workspace.footprints;
    footprints.resize(moves.size);
    int supply[Words * 64]{};
    for (int i = 0; i < (int)moves.size; ++i) {
        const Step &move = moves[i];
        typename Workspace<Words>::Footprint &step = footprints[i];
        step = {move.openBeforeChord ? 2 : 1, {}, {}, false};
        if (move.kind == Move::Kind::Chord) {
            const Target<Words> target(geometry, move, boardState);
            step.opens = target.cells;
            step.flags = target.flags & ~boardState.flags;
            step.opens.forEachSetBit([&](int cell) { ++supply[cell]; });
        } else if (move.kind == Move::Kind::Open) step.opens.set(move.cell);
    }
    for (int b = 0; b < (int)moves.size; ++b) {
        const Step &replaced = moves[b];
        const typename Workspace<Words>::Footprint &from = footprints[b];
        if (replaced.kind == Move::Kind::Unflag || !from.opens.any()) continue;
        int choices[2]{-1, -1};
        from.opens.forEachSetBit([&](int cell) {
            if (choices[0] < 0 || supply[cell] < supply[choices[0]]) {
                choices[1] = choices[0];
                choices[0] = cell;
            } else if (choices[1] < 0 || supply[cell] < supply[choices[1]]) choices[1] = cell;
        });
        Cells<Words> rare;
        if (choices[0] >= 0) rare.set(choices[0]);
        if (from.base > 1 && choices[1] >= 0) rare.set(choices[1]);
        const Cells<Words> around = adjacent[replaced.cell];
        const Cells<Words> required = Target<Words>(geometry, replaced, boardState).flags & around;
        for (int a = (int)moves.size - 1; a >= 0; --a) {
            if (a == (int)b || moves[a].kind != Move::Kind::Chord) continue;
            const typename Workspace<Words>::Footprint &to = footprints[a];
            if (!(to.opens & rare).any()) continue;
            const Cells<Words> extra = to.flags & ~from.flags;
            if ((from.opens & ~to.opens).popcount() + extra.popcount() > from.base - to.base) continue;
            bool payable = true;
            if (extra.any())
                for (int layoutIndex = 0; layoutIndex < (int)layouts.size; ++layoutIndex) {
                    const int id = layouts[layoutIndex];
                    if ((boards[id].mines & around) != required || !(extra & ~boards[id].mines).any()) continue;
                    payable = false;
                    break;
                }
            if (payable && (a < (int)b || to.base < from.base || to.opens != from.opens || to.flags != from.flags)) {
                footprints[b].removed = true;
                break;
            }
        }
    }
    int kept = 0;
    for (int i = 0; i < (int)moves.size; ++i)
        if (!footprints[i].removed) moves[kept++] = moves[i];
    moves.size = kept;
}

template <int Words>
void SearchMoves::Generation<Words>::postponeChords() {
    const vector<Cells<Words>> &adjacent = geometry.adjacent();
    const KnownLayout<Words> &first = boards[layouts[0]];
    Cells<Words> postponed;
    int count = 0;
    for (int i = 0; i < (int)moves.size; ++i) {
        const Step &move = moves[i];
        if (move.kind != Move::Kind::Chord || move.openBeforeChord || move.addFlags || move.removeFlags) continue;
        const Cells<Words> neighbors = adjacent[move.cell] & ~boardState.revealed;
        const Cells<Words> flags = neighbors & boardState.flags;
        const Cells<Words> reveals = neighbors & ~flags;
        const Cells<Words> hidden = ~(boardState.revealed | reveals);
        bool same = true;
        reveals.forEachSetBit([&](int cell) {
            if (!same) return;
            const int digit = first.digits[cell];
            if (!digit || (adjacent[cell] & hidden).popcount() > digit + 1) { same = false; return; }
            for (int layoutIndex = 0; layoutIndex < (int)layouts.size; ++layoutIndex)
                if (boards[layouts[layoutIndex]].digits[cell] != digit) { same = false; break; }
        });
        if (!same) continue;
        for (int layoutIndex = 0; layoutIndex < (int)layouts.size; ++layoutIndex)
            if ((boards[layouts[layoutIndex]].mines & neighbors) != flags) { same = false; break; }
        if (same) {
            postponed.set(move.cell);
            ++count;
        }
    }
    if (!count || count == (int)moves.size) return;
    int kept = 0;
    for (int i = 0; i < (int)moves.size; ++i)
        if (moves[i].kind != Move::Kind::Chord || moves[i].openBeforeChord || !postponed.test(moves[i].cell)) moves[kept++] = moves[i];
    moves.size = kept;
}

template <int Words> struct SearchMoves::Partition {
    const vector<Cells<Words>> &adjacent;
    const vector<KnownLayout<Words>> &boards;
    const Cells<Words> &flags;
    vector<int> &filtered, &sorted;
    vector<typename Result<Words>::Group> &groups;

    void splitOutcomes(int begin, int end, Cells<Words> shown, Cells<Words> pending) {
        while (pending.any()) {
            const int cell = pending.firstSetBit();
            pending.reset(cell);
            shown.set(cell);
            const int first = boards[filtered[begin]].digits[cell];
            int split = begin + 1;
            while (split < end && boards[filtered[split]].digits[cell] == first) ++split;
            const Cells<Words> expanded = pending | (adjacent[cell] & ~(shown | flags));
            if (split == end) {
                if (!first) pending = expanded;
                continue;
            }

            int count[9]{};
            count[first] = split - begin;
            for (int i = split; i < end; ++i) ++count[boards[filtered[i]].digits[cell]];
            int next[9], start = begin;
            for (int digit = 0; digit < 9; ++digit) {
                next[digit] = start;
                start += count[digit];
            }
            for (int i = begin; i < end; ++i) sorted[next[boards[filtered[i]].digits[cell]]++] = filtered[i];
            std::memcpy(filtered.data + begin, sorted.data + begin, sizeof(int) * (end - begin));
            for (int digit = 0, at = begin; digit < 9; ++digit) {
                if (count[digit]) splitOutcomes(at, next[digit], shown, digit == 0 ? expanded : pending);
                at = next[digit];
            }
            return;
        }
        groups.push_back({shown, {(unsigned int)begin, (unsigned int)(end - begin)}});
    }
};

template <int Words>
void SearchMoves::group(const Board::Geometry<Words> &geometry, const BoardState<Words> &boardState,
        const vector<KnownLayout<Words>> &boards, span<const int> layouts, const Step &move, Result<Words> &result) {
    const Target<Words> target(geometry, move, boardState);
    const bool chord = move.kind == Move::Kind::Chord;
    const Cells<Words> neighbors = chord ? geometry.adjacent()[move.cell] : Cells<Words>{};
    result.flags = target.flags;
    result.groups.size = 0;
    vector<int> &accepted = result.layouts.data;
    accepted.resize(layouts.size);
    int size = 0;
    for (int id : layouts)
        if (target.safe(boards[id].mines, neighbors)) accepted[size++] = id;
    accepted.size = size;
    result.directReveals = 0;
    if (!size) return;

    Workspace<Words> &workspace = getWorkspace<Words>();
    vector<int> &reordered = workspace.reordered;
    reordered.resize(accepted.size);
    Partition<Words>{geometry.adjacent(), boards, target.flags, accepted, reordered, result.groups}
        .splitOutcomes(0, accepted.size, boardState.revealed, target.cells);
    result.directReveals = target.cells.popcount();
}

template <int Words>
void SearchMoves::Generation<Words>::appendChords(int cell, Stage stage, bool openBeforeChord) {
    const int digit = boards[layouts[0]].digits[cell];
    const Cells<Words> hidden = geometry.adjacent()[cell] & ~boardState.revealed;
    const int reveals = hidden.popcount() - digit;
    if (reveals < (stage == Stage::Continuation ? 2 : 1)) return;
    const unsigned int mask = geometry.neighborFlags(cell, hidden);
    const unsigned int paid = geometry.neighborFlags(cell, hidden & boardState.flags);
    constexpr int absent = std::numeric_limits<int>::max();
    int first[256];
    std::fill_n(first, 256, absent);
    for (int layoutIndex = 0; layoutIndex < (int)layouts.size; ++layoutIndex) {
        const int id = layouts[layoutIndex];
        const unsigned int flags = geometry.neighborFlags(cell, boards[id].mines & hidden);
        first[flags] = std::min(first[flags], id);
    }
    // 按邻格旗位升序枚举，单开后双击按首个支持摆法的 ID 排序。
    unsigned int patterns[256];
    int count = 0;
    unsigned int flags = 0;
    do {
        if (first[flags] != absent) patterns[count++] = flags;
        flags = (flags - mask) & mask;
    } while (flags);
    if (openBeforeChord)
        std::sort(patterns, patterns + count, [&](unsigned int a, unsigned int b) { return first[a] < first[b]; });
    for (int k = 0; k < count; ++k) {
        const unsigned int added = patterns[k] & ~paid, removed = paid & ~patterns[k];
        if (MoveProof().dominatedChord(std::popcount(added), reveals, removed != 0)) continue;
        moves.push_back(Step(Move::Kind::Chord, cell, added, removed, openBeforeChord));
    }
}

template <int Words> void SearchMoves::Generation<Words>::run(Stage stage) {
    const bool root = stage == Stage::Root;
    const vector<Cells<Words>> &adjacent = geometry.adjacent();
    const int cells = geometry.board.cells;
    Cells<Words> everyMine(cells), anyMine;
    for (int layoutIndex = 0; layoutIndex < (int)layouts.size; ++layoutIndex) {
        const int id = layouts[layoutIndex];
        everyMine &= boards[id].mines;
        anyMine |= boards[id].mines;
    }
    moves.size = 0;
    const KnownLayout<Words> &representative = boards[layouts[0]];

    for (int cell = 0; cell < cells; ++cell) {
        if (boardState.revealed.test(cell)) {
            const int digit = representative.digits[cell];
            if (digit != 0) appendChords(cell, stage);
        } else if (!everyMine.test(cell)) {
            moves.push_back({boardState.flags.test(cell) ? Move::Kind::Unflag : Move::Kind::Open, cell});
        }
    }
    if (root) return;

    const bool flagsAreMines = !(boardState.flags & ~everyMine).any();
    Cells<Words> covered;
    if (flagsAreMines) {
        for (int i = 0; i < (int)moves.size; ++i) {
            const Step &move = moves[i];
            if (move.kind == Move::Kind::Chord && !move.addFlags && !move.removeFlags)
                covered |= adjacent[move.cell] & ~boardState.flags;
        }
    }

    Cells<Words> openAndChord;
    int kept = 0;
    for (int i = 0; i < (int)moves.size; ++i) {
        const Step move = moves[i];
        if (move.kind == Move::Kind::Open) {
            if (covered.test(move.cell)) continue;
            const int digit = representative.digits[move.cell];
            bool same = digit > 0 && !anyMine.test(move.cell);
            if (same)
                for (int layoutIndex = 0; layoutIndex < (int)layouts.size; ++layoutIndex) {
                    if (boards[layouts[layoutIndex]].digits[move.cell] == digit) continue;
                    same = false;
                    break;
                }
            if (same) {
                openAndChord.set(move.cell);
                continue;
            }
        }
        moves[kept++] = move;
    }
    moves.size = kept;
    // 单开这样的非零必安格不会拆分雷图，只有紧接着双击该格才值得单开。
    // 将两步合成一手，才能按完整代价做支配过滤并在优先队列中排序。
    openAndChord.forEachSetBit([&](int cell) { appendChords(cell, stage, true); });
    if (flagsAreMines) removeDominated();
    if (moves.size > 1) postponeChords();
}

template <int Words>
void SearchMoves::generate(const Board::Geometry<Words> &geometry, const BoardState<Words> &boardState,
        const vector<KnownLayout<Words>> &boards, const vector<int> &layouts, Stage stage, vector<Step> &moves) {
    Generation<Words>{geometry, boardState, boards, layouts, moves}.run(stage);
}

template void SearchMoves::KnownLayout<2>::assign(const Board::Geometry<2> &, const Cells<2> &);
template void SearchMoves::KnownLayout<4>::assign(const Board::Geometry<4> &, const Cells<4> &);
template void SearchMoves::KnownLayout<8>::assign(const Board::Geometry<8> &, const Cells<8> &);

template void SearchMoves::group<2>(const Board::Geometry<2> &, const BoardState<2> &,
    const vector<KnownLayout<2>> &, span<const int>, const Step &, Result<2> &);
template void SearchMoves::generate<2>(const Board::Geometry<2> &, const BoardState<2> &,
    const vector<KnownLayout<2>> &, const vector<int> &, Stage, vector<Step> &);

template void SearchMoves::group<4>(const Board::Geometry<4> &, const BoardState<4> &,
    const vector<KnownLayout<4>> &, span<const int>, const Step &, Result<4> &);
template void SearchMoves::generate<4>(const Board::Geometry<4> &, const BoardState<4> &,
    const vector<KnownLayout<4>> &, const vector<int> &, Stage, vector<Step> &);

template void SearchMoves::group<8>(const Board::Geometry<8> &, const BoardState<8> &,
    const vector<KnownLayout<8>> &, span<const int>, const Step &, Result<8> &);
template void SearchMoves::generate<8>(const Board::Geometry<8> &, const BoardState<8> &,
    const vector<KnownLayout<8>> &, const vector<int> &, Stage, vector<Step> &);

} // 命名空间 mss::thrp
