#include "algo/winrate_engine/long_term_risk/fifty_fifty/fifty_fifty.h"

#include <algorithm>
#include <bit>
#include <cmath>

#include "algo/winrate_engine/long_term_risk/fifty_fifty/template_data.h"
#include "core/algorithm/neighbors.h"
#include "core/compiler.h"

namespace mss::winrate {

struct FiftyFifty::Workspace {
    struct Constraint { int cells[8]; int count, sum; };
    struct Adjacent { int indices[8]; int count; };
    // 两个轴都只存待推导的 H 格，位列对应当前假设为雷的候选。
    Grid<unsigned long long> mines, safes;
    vector<probability::Basic::Mark> marks;
    vector<Constraint> constraints;
    vector<Adjacent> adjacent;
    vector<unsigned long long> active;
    vector<int> compact, cells;
    vector<unsigned long long> found;
    vector<int> pending;
    vector<unsigned char> queued;
};

MSS_NOINLINE FiftyFifty::Workspace &FiftyFifty::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

template <typename Constraint, typename Adjacent>
void FiftyFifty::propagate(const vector<Constraint> &constraints, const vector<Adjacent> &adjacent,
                          span<const unsigned long long> active, Grid<unsigned long long> &mines, Grid<unsigned long long> &safes) {
    Workspace &workspace = getWorkspace();
    vector<int> &pending = workspace.pending;
    vector<unsigned char> &queued = workspace.queued;
    const int words = active.size;
    pending.resize(0);
    queued.resize(constraints.size);
    for (int i = 0; i < (int)constraints.size; ++i) {
        pending.push_back(i);
        queued[i] = 1;
    }
    for (int head = 0; head < (int)pending.size; ++head) {
        const int index = pending[head];
        queued[index] = 0;
        const Constraint &constraint = constraints[index];
        for (int word = 0; word < words; ++word) {
            if (!active[word]) continue;
            unsigned long long mineCount[4] = {}, safeCount[4] = {};
            for (int i = 0; i < constraint.count; ++i) {
                const int id = constraint.cells[i];
                unsigned long long mineBits = mines[id][word], safeBits = safes[id][word];
                for (int bit = 0; bit < 4; ++bit) {
                    const unsigned long long nextMines = mineCount[bit] & mineBits, nextSafes = safeCount[bit] & safeBits;
                    mineCount[bit] ^= mineBits;
                    safeCount[bit] ^= safeBits;
                    mineBits = nextMines;
                    safeBits = nextSafes;
                }
            }
            unsigned long long forceSafe = active[word], forceMine = active[word];
            for (int bit = 0; bit < 4; ++bit) {
                forceSafe &= constraint.sum & (1 << bit) ? mineCount[bit] : ~mineCount[bit];
                forceMine &= (constraint.count - constraint.sum) & (1 << bit) ? safeCount[bit] : ~safeCount[bit];
            }
            for (int i = 0; i < constraint.count; ++i) {
                const int id = constraint.cells[i];
                const unsigned long long unknown = ~(mines[id][word] | safes[id][word]);
                const unsigned long long mineBits = forceMine & unknown, safeBits = forceSafe & unknown;
                if (!(mineBits | safeBits)) continue;
                mines[id][word] |= mineBits;
                safes[id][word] |= safeBits;
                const Adjacent &links = adjacent[id];
                for (int j = 0; j < links.count; ++j) {
                    const int neighbor = links.indices[j];
                    if (!queued[neighbor]) {
                        queued[neighbor] = 1;
                        pending.push_back(neighbor);
                    }
                }
            }
        }
    }
}

void FiftyFifty::detect(const Position::State &position, const Position::ProbabilityResult &probability,
                        const probability::Probability::Pool &probabilities, int prefix, Result &result) {
    using Kind = Result::Kind;
    Workspace &workspace = getWorkspace();
    vector<probability::Basic::Mark> &marks = workspace.marks;
    vector<int> &compact = workspace.compact;
    vector<int> &cells = workspace.cells;
    vector<Workspace::Adjacent> &adjacent = workspace.adjacent;
    vector<Workspace::Constraint> &constraints = workspace.constraints;
    Grid<unsigned long long> &mines = workspace.mines;
    Grid<unsigned long long> &safes = workspace.safes;
    vector<unsigned long long> &active = workspace.active;
    vector<unsigned long long> &found = workspace.found;
    const probability::ObservedBoard::Result &board = position.board;
    const int rows = board.cells.rows(), cols = board.cells.cols(), size = rows * cols;
    marks.resize(size);
    compact.resize(size);
    cells.resize(0);
    for (int cell = 0; cell < size; ++cell) {
        const long double p = probability::Probability().mineProbability(probability.boxes, probabilities, cell, board, position.basic, position.structure);
        const probability::Basic::Mark mark = p == 1.0L ? probability::Basic::Mark::F : p == 0.0L ? probability::Basic::Mark::S : position.basic.marks[0][cell];
        marks[cell] = mark;
        compact[cell] = -1;
        if (mark == probability::Basic::Mark::H) {
            compact[cell] = cells.size;
            cells.push_back(cell);
        }
    }
    const int count = cells.size, words = (count + 63) / 64;
    result.kind = Kind::None;
    result.cells.resize(0);
    if (count == 0) return;

    TemplateData templates;
    const TemplateData::Prefix &rules = templates.prefix(prefix);
    const span<const TemplateData::Pattern> patterns = templates.patterns(rules);
    adjacent.resize(count);
    constraints.resize(0);
    mines.resize(count, words, 0);
    safes.resize(count, words, 0);
    active.resize(words);
    found.resize(words);
    std::fill_n(active.data, words, 0);
    std::fill_n(found.data, words, 0);
    for (int i = 0; i < count; ++i) {
        adjacent[i].count = 0;
        mines[i][i / 64] = 1ULL << (i % 64);
        active[i / 64] |= mines[i][i / 64];
    }
    for (int row = 0; row < rows; ++row) for (int col = 0; col < cols; ++col) {
        if (!probability::ObservedBoard().isNumber(board.cells[row][col])) continue;
        Workspace::Constraint constraint{};
        constraint.sum = probability::ObservedBoard().numberValue(board.cells[row][col]);
        forEachAdjacent(row, col, rows, cols, [&](int r, int c) {
            const int cell = board.id(r, c);
            if (marks[cell] == probability::Basic::Mark::F) --constraint.sum;
            else if (marks[cell] == probability::Basic::Mark::H) constraint.cells[constraint.count++] = compact[cell];
        });
        if (constraint.count == 0) continue;
        for (int i = 0; i < constraint.count; ++i) {
            Workspace::Adjacent &links = adjacent[constraint.cells[i]];
            links.indices[links.count++] = constraints.size;
        }
        constraints.push_back(constraint);
    }
    propagate(constraints, adjacent, {active.data, words}, mines, safes);

    using Offset = TemplateData::Offset;
    const vectorPool<Offset> &points = templates.points(rules);

    for (int i = 0; i < count; ++i) {
        const int cell = cells[i];
        const Offset safe{cell / cols, cell % cols};
        for (int word = 0; word < words; ++word) {
            for (unsigned long long bits = safes[i][word] & ~found[word]; bits; bits &= bits - 1) {
                const int bitIndex = std::countr_zero(bits);
                const int root = cells[word * 64 + bitIndex];
                const Offset mine{root / cols, root % cols};
                const unsigned long long bit = 1ULL << bitIndex;
                const span<const TemplateData::Root> roots = templates.roots(rules, safe - mine);
                for (const TemplateData::Root &rooted : roots) {
                    const TemplateData::Pattern &pattern = patterns[rooted.pattern];
                    const span<const Offset> tiles(points.span(pattern.points).begin(), (int)pattern.points.count);
                    const int half = pattern.half;
                    const Offset anchor = mine - tiles[rooted.slot];
                    const bool rootInA = rooted.slot < half;
                    const int coreCount = 2 * half, safeSlot = rootInA ? half : 0;
                    bool fits = true;
                    for (int j = 0; j < coreCount; ++j) {
                        if (j == rooted.slot || j == safeSlot) continue;
                        const int id = tiles[j].cell(anchor, rows, cols);
                        const bool mustBeMine = (j < half) == rootInA;
                        if (id < 0 || marks[id] != probability::Basic::Mark::H || !((mustBeMine ? mines : safes)[compact[id]][word] & bit)) {
                            fits = false;
                            break;
                        }
                    }
                    if (!fits) continue;
                    for (int j = coreCount; j < tiles.size; ++j) {
                        const int id = tiles[j].cell(anchor, rows, cols);
                        if (id >= 0 && marks[id] != probability::Basic::Mark::F &&
                            !(marks[id] == probability::Basic::Mark::H && (mines[compact[id]][word] & bit))) {
                            fits = false;
                            break;
                        }
                    }
                    if (fits) {
                        found[word] |= bit;
                        break;
                    }
                }
            }
        }
    }
    for (int index = 0; index < count; ++index) if (found[index / 64] & (1ULL << (index % 64))) {
        const int cell = cells[index];
        const long double p = probability::Probability().mineProbability(probability.boxes, probabilities, cell, board, position.basic, position.structure);
        const bool forced = std::abs(p - 0.5L) <= 1e-9L;
        if (forced && result.kind != Kind::Forced) {
            result.cells.resize(0);
            result.kind = Kind::Forced;
        }
        if (result.kind != Kind::Forced) result.kind = Kind::Semi;
        if (forced || result.kind == Kind::Semi) result.cells.push_back(cell);
    }
}

} // 命名空间 mss::winrate
