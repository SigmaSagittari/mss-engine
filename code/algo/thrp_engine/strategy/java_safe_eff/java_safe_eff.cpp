#include "algo/thrp_engine/strategy/java_safe_eff/java_safe_eff.h"

#include <algorithm>
#include <cmath>

#include "algo/zini_engine/base/click_plans.h"
#include "core/compiler.h"

namespace mss::thrp {

struct JavaSafeEff::Workspace {
    struct Chord {
        zini::Move move;
        int gain, exposed;
    };
    Neighbors neighbors;
    zini::ClickPlans::Frontier frontier;
    vector<int> clears, exposure, chordAt;
    vector<Chord> chords;
    vector<char> nonzero;
    DynamicBitset safe, mines;
};

MSS_NOINLINE JavaSafeEff::Workspace &JavaSafeEff::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

bool JavaSafeEff::analyze(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                          const Config &config, Result &result) {
    using Cell = probability::ObservedBoard::CellState;
    using Chord = Workspace::Chord;
    Workspace &workspace = getWorkspace();
    vector<int> &clears = workspace.clears;
    clears.clear();
    auto add = [&](int cell) { clears.push_back(cell); };
    position.basic.safeCells(add);
    Position().safeCells(position, probability, positions.probabilities, add);
    if (Cancellation::Check().cancelled() || !clears.size) {
        WinRate().recommend(position, positions, config.winRate, clears);
        if (!clears.size) return false;
        result = {Result::Source::WinRate, zini::ClickPlans().open(clears[0]).move};
        return true;
    }

    const Grid<Cell> &digits = position.board.cells;
    const int rows = digits.rows(), cols = digits.cols(), count = rows * cols;
    Neighbors &neighbors = workspace.neighbors;
    neighbors.reset(rows, cols);
    zini::ClickPlans::Frontier &frontier = workspace.frontier;
    zini::ClickPlans().build(neighbors, position.board, frontier);
    DynamicBitset &safe = workspace.safe, &mines = workspace.mines;
    safe.resize(count);
    safe.clear();
    for (int i = 0; i < clears.size; ++i)
        safe.set(clears[i]);
    mines.resize(count);
    mines.clear();
    for (int cell = 0; cell < count; ++cell)
        if (position.basic.marks[0][cell] == probability::Basic::Mark::F || digits[0][cell] == Cell::ForcedMine) mines.set(cell);
    Position().mineCells(position, probability, positions.probabilities, [&](int cell) { mines.set(cell); });
    auto covered = [&](int cell) { return frontier.hidden.test(cell) && !mines.test(cell); };
    const DynamicBitset &paid = position.usedFlags;
    vector<int> &exposure = workspace.exposure;
    vector<Chord> &chords = workspace.chords;
    exposure.resize(count);
    std::fill_n(exposure.data, count, -1);
    vector<int> &chordAt = workspace.chordAt;
    chordAt.resize(count);
    std::fill_n(chordAt.data, count, -1);
    chords.clear();
    auto preferred = [](const Chord &a, const Chord &b) {
        if (a.gain != b.gain) return a.gain > b.gain;
        if (a.exposed != b.exposed) return a.exposed > b.exposed;
        return a.move.cell < b.move.cell;
    };
    for (int cell = 0; cell < count; ++cell) {
        if (!frontier.centers.test(cell) || digits[0][cell] == Cell::Num0) continue;
        int hidden = 0, known = 0, index = 0;
        std::uint8_t target = 0;
        span<const int> near = neighbors.adjacent(cell);
        for (int next : near) {
            if (mines.test(next)) {
                target |= 1U << index;
                ++known;
            } else
                hidden += covered(next);
            ++index;
        }
        if (!hidden || known != (int)digits[0][cell]) continue;
        zini::Move move = zini::ClickPlans().chord(neighbors, frontier, position.flags, cell, target).move;
        int gain = hidden - move.clicks(position);
        if (gain < 0) continue;
        int exposed = 0;
        for (int mine : near)
            if (mines.test(mine)) {
                for (int next : neighbors.adjacent(mine)) {
                    if (exposure[next] == cell || !covered(next)) continue;
                    exposure[next] = cell;
                    ++exposed;
                }
            }
        chordAt[cell] = chords.size;
        chords.push_back({move, gain, exposed});
    }

    vector<char> &nonzero = workspace.nonzero;
    nonzero.resize(count);
    std::fill_n(nonzero.data, count, 0);
    mines.forEachSetBit([&](int mine) {
        for (int cell : neighbors.adjacent(mine)) nonzero[cell] = 1;
    });

    // 先比较可能为零的明安格，再按格号比较邻接已知雷的明安格。
    int kept = 0;
    for (int i = 0; i < clears.size; ++i)
        if (!nonzero[clears[i]]) clears[kept++] = clears[i];
    clears.resize(kept);
    safe.forEachSetBit([&](int cell) {
        if (nonzero[cell]) clears.push_back(cell);
    });

    int first = -1;
    for (int i = 0; i < chords.size; ++i)
        if (first < 0 || preferred(chords[i], chords[first])) first = i;
    int firstGain = first < 0 ? 0 : chords[first].gain;
    const long double total = probability.totalWays;
    long double best = firstGain * total;
    zini::Move selected;
    if (first >= 0) selected = chords[first].move;
    int neutral = clears[0];
    bool hasNeutral = false;
    for (int i = 0; i < clears.size; ++i) {
        const int cell = clears[i];
        span<const int> near = neighbors.adjacent(cell);
        int digit = 0, reward = 0;
        bool candidate = !hasNeutral;
        for (int next : near) {
            if (mines.test(next)) {
                ++digit;
                reward -= !paid.test(next);
            } else if (covered(next)) {
                ++reward;
                candidate &= nonzero[next] != 0;
            }
        }
        if (candidate) {
            neutral = cell;
            hasNeutral = true;
        }
        reward -= digit != 0;
        if (reward <= firstGain) continue;
        probability::Observe::Result reading;
        Position().observe(position, probability, positions.probabilities, cell, reading);
        if (Cancellation::Check().cancelled()) return false;
        if (!digit) {
            // 先按十位小数四舍五入再与 0.375 比较。
            if (reading.probability[0] < 0.37499999995L) continue;
            if (std::none_of(reading.probability + 1, reading.probability + 10, [](long double p) { return p != 0; })) {
                result = {Result::Source::SafeEff, zini::ClickPlans().open(cell).move};
                return true;
            }
        }
        long double matching = std::round(reading.probability[digit] * total);
        long double gain = reward * matching;
        int prior = -1;
        for (int center : near) {
            int j = chordAt[center];
            if (j < 0) continue;
            const Chord &chord = chords[j];
            int r = chord.move.cell / cols, c = chord.move.cell % cols;
            // 先双击再开该格，只计第一招覆盖范围之外的新增收益和旗费。
            int second = -(digit != 0);
            for (int next : near) {
                if (std::abs(r - next / cols) <= 1 && std::abs(c - next % cols) <= 1) continue;
                if (mines.test(next))
                    second -= !paid.test(next);
                else
                    second += covered(next);
            }
            long double combined = chord.gain * total + second * matching;
            if (combined > gain || (combined == gain && (prior < 0 || preferred(chord, chords[prior])))) {
                gain = combined;
                prior = j;
            }
        }
        if (gain > best) {
            best = gain;
            selected = prior < 0 ? zini::ClickPlans().open(cell).move : chords[prior].move;
        }
    }
    result = {Result::Source::SafeEff, selected.cell < 0 ? zini::ClickPlans().open(neutral).move : selected};
    return true;
}

} // 命名空间 mss::thrp
