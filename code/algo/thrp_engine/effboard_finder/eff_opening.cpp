#include "algo/thrp_engine/effboard_finder/eff_opening.h"

#include <algorithm>
#include <bit>
#include <cstring>

#include "algo/thrp_engine/dom/dom.h"
#include "core/algorithm/neighbors.h"
#include "game/game.h"
#include "core/compiler.h"
#include "core/datastructure/span.h"
#include "core/datastructure/vector_pool.h"

namespace mss {

struct EffOpening::Workspace {
    enum { blockSize = 128 };
    int rows, cols;
    vector<thrp::Board::Neighbors> adjacent;
    vector<int> rank, byRank;
    vector<std::uint8_t> priority, upper;

    Workspace() : rows(0), cols(0) {}

    void prepare(int height, int width) {
        if (rows == height && cols == width) return;
        rows = 0;
        const int count = height * width;
        adjacent.resize(count);
        rank.resize(8 * count);
        byRank.resize(8 * count);
        for (int cell = 0; cell < count; ++cell) {
            const int row = cell / width, col = cell % width;
            thrp::Board::Neighbors &near = adjacent[cell];
            near.count = 0;
            forEachAdjacent(row, col, height, width, [&](int y, int x) { near.cells[near.count++] = y * width + x; });
            for (int direction = 0; direction < 8; ++direction) {
                const int y = direction & 1 ? height - 1 - row : row;
                const int x = direction & 2 ? width - 1 - col : col;
                const int order = direction & 4 ? x * height + y : y * width + x;
                rank[direction * count + cell] = order;
                byRank[direction * count + order] = cell;
            }
        }

        // 每次模拟覆写有效格和块。补齐区只用于整字读取，分数始终为零。
        const int blocks = (count + blockSize - 1) / blockSize;
        priority.resize((count + 15) & ~15);
        upper.resize(blocks == 1 ? 1 : (blocks + 15) & ~15);
        std::fill(priority.data + count, priority.data + priority.size, 0);
        std::fill(upper.data + blocks, upper.data + upper.size, 0);
        rows = height;
        cols = width;
    }

    struct Layout {
        struct Cell {
            // 零格记所属区，数字格记最后访问它的零区。
            int region;
            std::int8_t digit, adjacentRegions, score;
            std::uint8_t opened; // 每个方向占一位，雷格的置位表示已插旗。
        };

        vector<Cell> cells;
        vectorPool<int> zeros, boundary;
        struct Region { vectorPool<int>::vector boundary; std::uint8_t opened; };
        vector<Region> regions;
        vectorPool<int>::vector largest;
    } layout;
};

MSS_NOINLINE EffOpening::Workspace &EffOpening::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

template <bool identity> struct EffOpening::Simulation {
    using Layout = Workspace::Layout;
    using Cell = Layout::Cell;

    Layout &layout;
    const vector<thrp::Board::Neighbors> &adjacent;
    int directionBit, count, remaining;

    int highest(span<const std::uint8_t> values) const {
        std::uint8_t best = 0;
        for (std::uint8_t value : values) best = std::max(best, value);
        return best;
    }

    int firstAtLeast(span<const std::uint8_t> values, int score) const {
        constexpr unsigned long long high = 0x8080808080808080ULL;
        const unsigned long long threshold = 0x0101010101010101ULL * score;
        for (int i = 0; i < values.size; i += 8) {
            unsigned long long packed;
            std::memcpy(&packed, values.begin() + i, sizeof(packed));
            // 各字节的高位单独承接借位，保留下来的高位对应达到分数的格。
            const unsigned long long matches = ((packed | high) - threshold) & high;
            if (matches) return i + (std::endian::native == std::endian::little ? std::countr_zero(matches) : std::countl_zero(matches)) / 8;
        }
        return values.size;
    }

    int simulate(span<const int> rank, span<const int> ordered, vector<std::uint8_t> &scores, vector<std::uint8_t> &upper);

    template <int delta> void change(int cell, span<const int> rank, vector<std::uint8_t> &scores, vector<std::uint8_t> &upper) {
        const int order = identity ? cell : rank[cell];
        std::uint8_t &score = scores[order];
        score += delta;
        if constexpr (delta > 0) {
            std::uint8_t &maximum = upper[order / Workspace::blockSize];
            maximum = std::max(maximum, score);
        }
    }

    template <typename Reveal>
    int play(span<const int> rank, span<const int> ordered, vector<std::uint8_t> &scores,
             vector<std::uint8_t> &upper, const Reveal &reveal);
};

template <bool identity>
int EffOpening::Simulation<identity>::simulate(span<const int> rank, span<const int> ordered,
        vector<std::uint8_t> &scores, vector<std::uint8_t> &upper) {
    return play(rank, ordered, scores, upper, [&](int index) {
        vector<Cell> &cells = layout.cells;
        Cell &cell = cells[index];
        std::uint8_t &opened = cell.digit ? cell.opened : layout.regions[cell.region].opened;
        if (opened & directionBit) return;
        opened |= directionBit;
        if (cell.adjacentRegions && cell.digit) {
            change<1>(index, rank, scores, upper);
            return;
        }
        --remaining;
        if (cell.digit) {
            const thrp::Board::Neighbors &near = adjacent[index];
            for (int i = 0, end = near.count; i < end; ++i) change<-1>(near.cells[i], rank, scores, upper);
        } else {
            for (int edge : layout.boundary.span(layout.regions[cell.region].boundary)) {
                if (cells[edge].opened & directionBit) change<-1>(edge, rank, scores, upper);
                cells[edge].opened |= directionBit;
            }
        }
    });
}

template <bool identity> template <typename Reveal>
int EffOpening::Simulation<identity>::play(span<const int> rank, span<const int> ordered,
        vector<std::uint8_t> &scores, vector<std::uint8_t> &upper, const Reveal &reveal) {
    vector<Cell> &cells = layout.cells;
    constexpr int blockSize = Workspace::blockSize;
    const int size = scores.size, blocks = (count + blockSize - 1) / blockSize;
    int clicks = 0;
    // 可选分数从 64 起。停用格设为 32，后续最多增加九分。
    constexpr int bias = 64, inactive = 32;
    for (int order = 0; order < count; ++order) {
        const Cell &cell = cells[identity ? order : ordered[order]];
        scores[order] = cell.digit > 0 ? bias + cell.score : inactive;
    }
    for (int start = 0; start < size; start += blockSize)
        upper[start / blockSize] = highest({scores.data + start, std::min<int>(blockSize, size - start)});
    for (;;) {
        const int paddedBlocks = (blocks + 15) & ~15;
        const int best = blocks == 1 ? upper[0] : highest({upper.data, paddedBlocks});
        if (best < bias) break;
        const int block = blocks == 1 ? 0 : firstAtLeast({upper.data, paddedBlocks}, best);
        const int start = block * blockSize;
        const int length = std::min<int>(blockSize, size - start);
        const int offset = firstAtLeast({scores.data + start, length}, best);
        // 这段最高分已经下降，更新缓存的上界后重新按方向顺序选格。
        if (offset == length) {
            upper[block] = highest({scores.data + start, length});
            continue;
        }
        const int order = start + offset;
        const int index = identity ? order : ordered[order];
        scores[order] = inactive;
        if (!(cells[index].opened & directionBit)) {
            ++clicks;
            reveal(index);
        }
        const thrp::Board::Neighbors &near = adjacent[index];
        for (int j = 0, end = near.count; j < end; ++j) {
            const int flag = near.cells[j];
            if (cells[flag].digit >= 0 || (cells[flag].opened & directionBit)) continue;
            cells[flag].opened |= directionBit;
            ++clicks;
            const thrp::Board::Neighbors &around = adjacent[flag];
            for (int k = 0, end = around.count; k < end; ++k) change<1>(around.cells[k], rank, scores, upper);
        }
        ++clicks;
        for (int j = 0, end = near.count; j < end; ++j)
            if (cells[near.cells[j]].digit >= 0) reveal(near.cells[j]);
    }
    return clicks + remaining;
}

struct EffOpening::Search {
    const vector<thrp::Board::Neighbors> &adjacent;
    const vector<int> &rank, &byRank;
    Workspace::Layout &layout;
    vector<std::uint8_t> &priority, &upper;

    int prepare(const Grid<char> &mines);
    int simulate(int direction, int threeBV);

    template <typename NeedsMore> int tryOtherDirections(int clicks, int threeBV, const NeedsMore &needsMore) {
        for (int direction = 1; direction < 8 && needsMore(clicks); ++direction)
            clicks = std::min(clicks, simulate(direction, threeBV));
        return clicks;
    }

    void check(const Config &config, Result &result);
};

int EffOpening::Search::prepare(const Grid<char> &mines) {
    using Layout = Workspace::Layout;
    using Cell = Layout::Cell;
    const int count = adjacent.size;
    vector<Cell> &cells = layout.cells;
    vector<Layout::Region> &regions = layout.regions;
    vectorPool<int> &zeros = layout.zeros, &boundary = layout.boundary;
    vectorPool<int>::vector &largest = layout.largest;
    cells.resize(count);
    std::fill_n(cells.data, count, Cell{-1, 0, 0, 0, 0});
    regions.size = zeros.data.size = boundary.data.size = 0;
    for (int index = 0; index < count; ++index) {
        if (!mines[0][index]) continue;
        // 此后的邻雷计数最多加八次，雷格的数字始终为负。
        cells[index].digit = -9;
        const thrp::Board::Neighbors &near = adjacent[index];
        for (int j = 0, end = near.count; j < end; ++j) ++cells[near.cells[j]].digit;
    }

    largest = {0, 0};
    for (int index = 0; index < count; ++index) {
        if (cells[index].digit || cells[index].region >= 0) continue;
        const int id = regions.size;
        vectorPool<int>::vector region = zeros.push_back();
        vectorPool<int>::vector edge = boundary.push_back();
        zeros.push_back(region, index);
        cells[index].region = id;
        for (int i = 0; i < (int)region.count; ++i) {
            const thrp::Board::Neighbors &near = adjacent[zeros.data[region.offset + i]];
            for (int j = 0, end = near.count; j < end; ++j) {
                const int next = near.cells[j];
                Cell &cell = cells[next];
                // 零格旁没有雷，相邻的零格也都属于同一区。
                if (cell.region == id) continue;
                cell.region = id;
                if (!cell.digit) zeros.push_back(region, next);
                else {
                    ++cell.adjacentRegions;
                    boundary.push_back(edge, next);
                }
            }
        }
        regions.push_back({edge, 0});
        if (region.count > largest.count) largest = region;
    }
    if (!regions.size) return std::count(mines[0], mines[0] + count, 0);

    int minimumOpens = regions.size;
    for (int i = 0; i < count; ++i) {
        Cell &cell = cells[i];
        if (cell.digit <= 0) continue;
        cell.score += std::max(0, cell.adjacentRegions - 1) - 1 - cell.digit;
        if (cell.adjacentRegions) continue;
        ++minimumOpens;
        const thrp::Board::Neighbors &near = adjacent[i];
        for (int j = 0, end = near.count; j < end; ++j) ++cells[near.cells[j]].score;
    }

    return minimumOpens;
}

int EffOpening::Search::simulate(int direction, int threeBV) {
    const int count = adjacent.size;
    if (!direction) return Simulation<true>{layout, adjacent, 1, count, threeBV}.simulate({}, {}, priority, upper);
    const int start = direction * count;
    Simulation<false> simulation{layout, adjacent, 1 << direction, count, threeBV};
    return simulation.simulate({rank.data + start, count}, {byRank.data + start, count}, priority, upper);
}

void EffOpening::Search::check(const Config &config, Result &result) {
    const Grid<char> &mines = result.minefield;
    const int count = adjacent.size;
    const double target = config.target;
    const int extraClicks = config.extraClicks;
    const int threeBV = prepare(mines);
    if (!layout.regions.size) return;

    const double scaled = 100.0 * threeBV;
    int clicks = simulate(0, threeBV);
    const int budget = (int)std::min<double>(count, scaled / target), ceiling = budget + extraClicks;
    if (extraClicks) {
        const int adjusted = 115 * clicks - 15 * threeBV - 200;
        if (clicks > ceiling && (adjusted < 0 || adjusted > 100 * ceiling)) return;
    } else if (scaled < target * clicks && scaled / (threeBV - 1.15 * (threeBV - clicks) - 2) < target) return;

    clicks = tryOtherDirections(clicks, threeBV, [&](int next) { return scaled < target * next; });
    const bool checked = scaled < target * clicks && extraClicks && clicks <= ceiling;
    if (checked) {
        ++result.domCalls;
        const ThrPDom::Result minimum = ThrPDom().minimum(mines, budget);
        if (!minimum.found()) return;
        clicks = minimum.clicks;
    }
    if (scaled < target * clicks) return;
    const vectorPool<int>::vector region = layout.largest;
    result.opening.resize(region.count);
    std::copy_n(layout.zeros.span(region).begin(), region.count, result.opening.data);
    result.found = true;
}

EffOpening::Estimate EffOpening::estimate(const Grid<char> &mines, int targetPercent) {
    Workspace &workspace = getWorkspace();
    workspace.prepare(mines.rows(), mines.cols());
    const vector<thrp::Board::Neighbors> &adjacent = workspace.adjacent;
    const vector<int> &rank = workspace.rank, &byRank = workspace.byRank;
    Workspace::Layout &layout = workspace.layout;
    vector<std::uint8_t> &priority = workspace.priority, &upper = workspace.upper;
    Search search{adjacent, rank, byRank, layout, priority, upper};
    const int threeBV = search.prepare(mines);
    if (!layout.regions.size) return {threeBV, threeBV};
    const int first = search.simulate(0, threeBV);
    const int clicks = search.tryOtherDirections(first, threeBV, [&](int next) {
        return 100LL * threeBV <= (long long)targetPercent * next;
    });
    return {threeBV, clicks};
}

void EffOpening::find(int rows, int cols, int mines, U128 seed, const Config &config, Result &result,
        const std::function<bool(int, std::chrono::steady_clock::duration)> &stop) {
    Workspace &workspace = getWorkspace();
    workspace.prepare(rows, cols);
    const vector<thrp::Board::Neighbors> &adjacent = workspace.adjacent;
    const vector<int> &rank = workspace.rank, &byRank = workspace.byRank;
    Workspace::Layout &layout = workspace.layout;
    vector<std::uint8_t> &priority = workspace.priority, &upper = workspace.upper;
    Search search{adjacent, rank, byRank, layout, priority, upper};
    result.found = false;
    result.attempts = result.domCalls = 0;
    result.opening.size = 0;
    result.nextSeed = seed;
    Grid<char> &candidate = result.minefield;
    candidate.resize(rows, cols, 0);
    const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
    Minefield minefield;
    for (;;) {
        result.seed = result.nextSeed;
        Random random(result.seed.lo, result.seed.hi);
        minefield.generate(candidate, mines, random);
        result.nextSeed = {random.next(), random.next()};
        ++result.attempts;
        search.check(config, result);
        if (result.found) return;
        if (stop(result.attempts, std::chrono::steady_clock::now() - started)) {
            candidate.resize(0, 0, 0);
            return;
        }
        candidate.fill(0);
    }
}

} // 命名空间 mss
