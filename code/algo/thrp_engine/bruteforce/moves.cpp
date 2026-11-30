#include "algo/thrp_engine/bruteforce/moves.h"
#include "core/compiler.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace mss {

template <int Words> struct ThrPMoves<Words>::Workspace {
    struct Footprint { int base; ThrPCells<Words> opens, flags; };
    vector<int> filtered, sorted;
    vector<Footprint> footprints;
    vector<std::uint8_t> removed;
};

template <int Words> MSS_NOINLINE ThrPMoves<Words>::Workspace &ThrPMoves<Words>::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

template <int Words> int ThrPMoves<Words>::clicks(const ThrPMove &move) {
    if (move.kind != ThrPMove::Kind::Chord && move.kind != ThrPMove::Kind::OpenAndChord) return 1;
    return 1 + (move.kind == ThrPMove::Kind::OpenAndChord) + std::popcount(move.addFlags) + std::popcount(move.removeFlags);
}

template <int Words> ThrPMoves<Words>::Targets ThrPMoves<Words>::targets(const ThrPGeometry<Words> &geometry, const ThrPMove &move, const ThrPView<Words> &view) {
    Targets result{view.flags, {}};
    if (move.kind == ThrPMove::Kind::Unflag) result.flags.reset(move.cell);
    else if (move.kind == ThrPMove::Kind::Open) result.cells.set(move.cell);
    else if (move.kind == ThrPMove::Kind::Chord || move.kind == ThrPMove::Kind::OpenAndChord) {
        const int *neighbors = geometry.board.neighbors[move.cell].cells;
        for (unsigned mask = move.addFlags; mask; mask &= mask - 1) result.flags.set(neighbors[std::countr_zero(mask)]);
        for (unsigned mask = move.removeFlags; mask; mask &= mask - 1) result.flags.reset(neighbors[std::countr_zero(mask)]);
        result.cells = geometry.adjacent[move.cell] & ~(view.revealed | result.flags);
        if (move.kind == ThrPMove::Kind::OpenAndChord) result.cells.set(move.cell);
    }
    return result;
}

template <int Words> bool ThrPMoves<Words>::play(const ThrPGeometry<Words> &geometry, const ThrPMove &move, const ThrPView<Words> &view, const ThrPStrategyBoard<Words> &board, ThrPView<Words> &next) {
    const ThrPCells<Words> *adjacent = geometry.adjacent;
    const Targets target = targets(geometry, move, view);
    if ((target.cells & board.mines).any()) return false;
    const bool chord = move.kind == ThrPMove::Kind::Chord || move.kind == ThrPMove::Kind::OpenAndChord;
    if (chord && (adjacent[move.cell] & board.mines) != (adjacent[move.cell] & target.flags)) return false;
    next = {view.revealed, target.flags};
    ThrPCells<Words> &revealed = next.revealed;
    ThrPCells<Words> pending = target.cells;
    while (pending.any()) {
        const int cell = pending.firstSetBit();
        pending.reset(cell);
        revealed.set(cell);
        if (board.digits[cell] == 0) pending |= adjacent[cell] & ~(revealed | target.flags);
    }
    return true;
}

template <int Words> int ThrPMoves<Words>::group(const ThrPGeometry<Words> &geometry, const ThrPMove &move, const ThrPView<Words> &view, const vector<ThrPStrategyBoard<Words>> &boards, span<const int> layouts, Result &result) {
    const ThrPCells<Words> *adjacent = geometry.adjacent;
    const Targets target = targets(geometry, move, view);
    const bool chord = move.kind == ThrPMove::Kind::Chord || move.kind == ThrPMove::Kind::OpenAndChord;
    const ThrPCells<Words> neighbors = chord ? adjacent[move.cell] : ThrPCells<Words>{};
    const ThrPCells<Words> needed = neighbors & target.flags;
    result.flags = target.flags;
    result.groups.size = 0;
    result.layouts.data.size = 0;
    Workspace &workspace = getWorkspace();
    vector<int> &filtered = workspace.filtered, &sorted = workspace.sorted;
    filtered.resize(layouts.size);
    int accepted = 0;
    for (int id : layouts) {
        const ThrPCells<Words> &mines = boards[id].mines;
        if ((target.cells & mines).any() || (chord && (mines & neighbors) != needed)) continue;
        filtered[accepted++] = id;
    }
    if (!accepted) return 0;
    sorted.resize(accepted);
    result.layouts.data.resize(accepted);

    auto partition = [&](auto &self, int begin, int end, ThrPCells<Words> shown, ThrPCells<Words> pending) -> void {
        while (pending.any()) {
            const int cell = pending.firstSetBit();
            pending.reset(cell);
            shown.set(cell);
            const int first = boards[filtered[begin]].digits[cell];
            int split = begin + 1;
            while (split < end && boards[filtered[split]].digits[cell] == first) ++split;
            const ThrPCells<Words> expanded = pending | (adjacent[cell] & ~(shown | target.flags));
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
                if (count[digit]) self(self, at, next[digit], shown, digit == 0 ? expanded : pending);
                at = next[digit];
            }
            return;
        }
        std::memcpy(result.layouts.data.data + begin, filtered.data + begin, sizeof(int) * (end - begin));
        result.groups.push_back({shown, {(std::size_t)begin, (std::size_t)(end - begin)}});
    };
    partition(partition, 0, accepted, view.revealed, target.cells);
    return target.cells.popcount();
}

template <int Words> void ThrPMoves<Words>::moves(const ThrPGeometry<Words> &geometry, const ThrPView<Words> &view, const vector<ThrPStrategyBoard<Words>> &boards, span<const int> layouts, bool root, vector<ThrPMove> &moves) {
    const ThrPCells<Words> *adjacent = geometry.adjacent;
    const int cells = geometry.board.cells;
    ThrPCells<Words> everyMine(cells), anyMine;
    for (int id : layouts) {
        everyMine &= boards[id].mines;
        anyMine |= boards[id].mines;
    }
    moves.size = 0;
    const ThrPStrategyBoard<Words> &representative = boards[layouts[0]];
    auto chords = [&](int cell, int digit, ThrPMove::Kind kind) {
        const ThrPCells<Words> hidden = adjacent[cell] & ~view.revealed;
        if (hidden.popcount() <= digit + !root) return;
        int first[256];
        std::fill_n(first, 256, std::numeric_limits<int>::max());
        const ThrPBoard::Neighbors &neighbors = geometry.board.neighbors[cell];
        int nearby[8], offsets[8], count = 0;
        unsigned paid = 0;
        for (int i = 0; i < neighbors.count; ++i) {
            const int other = neighbors.cells[i];
            if (!hidden.test(other)) continue;
            nearby[count] = other;
            offsets[count++] = i;
            paid |= view.flags.test(other) << i;
        }
        for (int id : layouts) {
            unsigned pattern = 0;
            for (int i = 0; i < count; ++i) pattern |= (unsigned)boards[id].mines.test(nearby[i]) << i;
            first[pattern] = std::min(first[pattern], id);
        }
        int patterns[256], variants = 0;
        for (int pattern = 0; pattern < (1 << count); ++pattern)
            if (first[pattern] != std::numeric_limits<int>::max()) patterns[variants++] = pattern;
        if (kind == ThrPMove::Kind::OpenAndChord)
            std::sort(patterns, patterns + variants, [&](int a, int b) { return first[a] < first[b]; });
        for (int k = 0; k < variants; ++k) {
            const int pattern = patterns[k];
            unsigned flags = 0;
            for (int i = 0; i < count; ++i)
                if (pattern & (1 << i)) flags |= 1U << offsets[i];
            moves.push_back(ThrPMove(kind, cell, flags & ~paid, paid & ~flags));
        }
    };

    for (int cell = 0; cell < cells; ++cell) {
        if (view.revealed.test(cell)) {
            const int digit = representative.digits[cell];
            if (digit != 0) chords(cell, digit, ThrPMove::Kind::Chord);
        } else if (!everyMine.test(cell)) {
            moves.push_back({view.flags.test(cell) ? ThrPMove::Kind::Unflag : ThrPMove::Kind::Open, cell});
        }
    }
    if (root) return;

    const bool flagsAreMines = !(view.flags & ~everyMine).any();
    ThrPCells<Words> covered;
    if (flagsAreMines) {
        for (std::size_t i = 0; i < moves.size; ++i) {
            const ThrPMove &move = moves[i];
            if (move.kind == ThrPMove::Kind::Chord && !move.addFlags && !move.removeFlags)
                covered |= adjacent[move.cell] & ~view.flags;
        }
    }

    ThrPCells<Words> openAndChord;
    std::size_t kept = 0;
    for (std::size_t i = 0; i < moves.size; ++i) {
        const ThrPMove move = moves[i];
        if (move.kind == ThrPMove::Kind::Open) {
            if (covered.test(move.cell)) continue;
            const int digit = representative.digits[move.cell];
            bool same = digit > 0 && digit < 9 && !anyMine.test(move.cell);
            if (same)
                for (int id : layouts) {
                    if (boards[id].digits[move.cell] == digit) continue;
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
    openAndChord.forEachSetBit([&](int cell) { chords(cell, representative.digits[cell], ThrPMove::Kind::OpenAndChord); });
    if (flagsAreMines) removeDominated(geometry, view, boards, layouts, moves);
    if (moves.size > 1) postponeChords(geometry, view, boards, layouts, moves);
}

template <int Words> void ThrPMoves<Words>::removeDominated(const ThrPGeometry<Words> &geometry, const ThrPView<Words> &view, const vector<ThrPStrategyBoard<Words>> &boards, span<const int> layouts, vector<ThrPMove> &moves) {
    const ThrPCells<Words> *adjacent = geometry.adjacent;
    // 基础点击以外只比较多插的旗和仍须单开的格。相同代价与覆盖保留较早生成的一手。
    Workspace &workspace = getWorkspace();
    vector<typename Workspace::Footprint> &footprints = workspace.footprints;
    vector<std::uint8_t> &removed = workspace.removed;
    footprints.resize(moves.size);
    removed.resize(moves.size);
    int supply[Words * 64]{};
    for (std::size_t i = 0; i < moves.size; ++i) {
        const ThrPMove &move = moves[i];
        typename Workspace::Footprint &step = footprints[i];
        step = {move.kind == ThrPMove::Kind::OpenAndChord ? 2 : 1, {}, {}};
        removed[i] = 0;
        if (move.kind == ThrPMove::Kind::Chord || move.kind == ThrPMove::Kind::OpenAndChord) {
            const Targets target = targets(geometry, move, view);
            step.opens = target.cells;
            step.flags = target.flags & ~view.flags;
            step.opens.forEachSetBit([&](int cell) { ++supply[cell]; });
        } else if (move.kind == ThrPMove::Kind::Open) step.opens.set(move.cell);
    }
    for (std::size_t b = 0; b < moves.size; ++b) {
        const ThrPMove &replaced = moves[b];
        const typename Workspace::Footprint &from = footprints[b];
        if (replaced.kind == ThrPMove::Kind::Unflag || !from.opens.any()) continue;
        int choices[2]{-1, -1};
        from.opens.forEachSetBit([&](int cell) {
            if (choices[0] < 0 || supply[cell] < supply[choices[0]]) {
                choices[1] = choices[0];
                choices[0] = cell;
            } else if (choices[1] < 0 || supply[cell] < supply[choices[1]]) choices[1] = cell;
        });
        for (int d = 0; d < from.base && choices[d] >= 0 && !removed[b]; ++d) {
            for (int a = (int)moves.size - 1; a >= 0; --a) {
                if (a == (int)b || (moves[a].kind != ThrPMove::Kind::Chord && moves[a].kind != ThrPMove::Kind::OpenAndChord)) continue;
                const typename Workspace::Footprint &to = footprints[a];
                if (!to.opens.test(choices[d])) continue;
                const ThrPCells<Words> extra = to.flags & ~from.flags;
                if ((from.opens & ~to.opens).popcount() + extra.popcount() > from.base - to.base) continue;
                if (extra.any()) {
                    bool pay = true;
                    const ThrPCells<Words> around = adjacent[replaced.cell];
                    const ThrPCells<Words> required = targets(geometry, replaced, view).flags & around;
                    for (int id : layouts)
                        if ((boards[id].mines & around) == required && (extra & ~boards[id].mines).any()) pay = false;
                    if (!pay) continue;
                }
                if (a < (int)b || to.base < from.base || to.opens != from.opens || to.flags != from.flags) {
                    removed[b] = 1;
                    break;
                }
            }
        }
    }
    std::size_t kept = 0;
    for (std::size_t i = 0; i < moves.size; ++i)
        if (!removed[i]) moves[kept++] = moves[i];
    moves.size = kept;
}

template <int Words> void ThrPMoves<Words>::postponeChords(const ThrPGeometry<Words> &geometry, const ThrPView<Words> &view, const vector<ThrPStrategyBoard<Words>> &boards, span<const int> layouts, vector<ThrPMove> &moves) {
    const ThrPCells<Words> *adjacent = geometry.adjacent;
    const ThrPStrategyBoard<Words> &first = boards[layouts[0]];
    ThrPCells<Words> postponed;
    std::size_t count = 0;
    for (std::size_t i = 0; i < moves.size; ++i) {
        const ThrPMove &move = moves[i];
        if (move.kind != ThrPMove::Kind::Chord || move.addFlags || move.removeFlags) continue;
        const ThrPCells<Words> neighbors = adjacent[move.cell] & ~view.revealed;
        const ThrPCells<Words> flags = neighbors & view.flags;
        const ThrPCells<Words> reveals = neighbors & ~flags;
        const ThrPCells<Words> hidden = ~(view.revealed | reveals);
        bool same = true;
        reveals.forEachSetBit([&](int cell) {
            if (!same) return;
            const int digit = first.digits[cell];
            if (!digit || (adjacent[cell] & hidden).popcount() > digit + 1) { same = false; return; }
            for (int id : layouts)
                if (boards[id].digits[cell] != digit) { same = false; break; }
        });
        if (!same) continue;
        for (int id : layouts)
            if ((boards[id].mines & neighbors) != flags) { same = false; break; }
        if (same) {
            postponed.set(move.cell);
            ++count;
        }
    }
    if (!count || count == moves.size) return;
    std::size_t kept = 0;
    for (std::size_t i = 0; i < moves.size; ++i)
        if (moves[i].kind != ThrPMove::Kind::Chord || !postponed.test(moves[i].cell)) moves[kept++] = moves[i];
    moves.size = kept;
}

template struct ThrPMoves<2>;
template struct ThrPMoves<4>;
template struct ThrPMoves<8>;

} // 命名空间 mss
