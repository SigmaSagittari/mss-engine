#include "algo/thrp_engine/board_gen/eff_board_gen.h"

#include <algorithm>
#include <bit>
#include <cstring>

#include "algo/thrp_engine/base/scoring.h"
#include "algo/thrp_engine/base/topology.h"
#include "algo/thrp_engine/dom/dom_solver.h"
#include "core/assert.h"
#include "core/compiler.h"
#include "core/datastructure/vector_pool.h"
#include "game/game.h"

namespace mss::thrp {

struct EffBoardGen::Workspace {
    enum { blockSize = 256 };
    // 可选分数从 64 起。停用格设为 32，后续最多增加九分。
    enum { bias = 64, inactive = 32 };
    Topology topology;
    vector<int> rank, byRank;
    vector<std::uint8_t> priority, upper;
    struct Layout {
        struct Cell {
            // 零格记所属区，数字格记最后访问它的零区。
            int region;
            std::int8_t digit, adjacentRegions, score;
            std::uint8_t opened; // 每个方向占一位，雷格的置位表示已插旗。
        };

        vector<Cell> cells;
        vectorPool<int> zeros, boundary;
        struct Region {
            vectorPool<int>::vector boundary;
            std::uint8_t opened;
        };
        vector<Region> regions;
        vectorPool<int>::vector largest;
    } layout;
};

MSS_NOINLINE EffBoardGen::Workspace &EffBoardGen::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

void EffBoardGen::prepare(int rows, int cols, Ratio target) {
    assert_(target.numerator > 0 && target.denominator > 0, "效率门槛须为有限正数");
    Workspace &workspace = getWorkspace();
    Topology &topology = workspace.topology;
    if (rows == topology.rows() && cols == topology.cols() && rows > 0) return;
    topology.reset(rows, cols);
    const int count = topology.cellCount();
    vector<int> &rank = workspace.rank, &byRank = workspace.byRank;
    rank.resize(7LL * count);
    byRank.resize(7LL * count);
    for (int direction = 1; direction < 8; ++direction) {
        mss::size_t start = (mss::size_t)(direction - 1) * count;
        for (int cell = 0; cell < count; ++cell) {
            int y = cell / cols, x = cell % cols;
            if (direction & 1) y = rows - 1 - y;
            if (direction & 2) x = cols - 1 - x;
            int order = direction & 4 ? x * rows + y : y * cols + x;
            rank[start + cell] = order;
            byRank[start + order] = cell;
        }
    }
    vector<std::uint8_t> &priority = workspace.priority, &upper = workspace.upper;
    // 按整字查找最高分，补齐区域恒为零。
    int blocks = (count - 1) / Workspace::blockSize + 1;
    priority.resize((count + 15LL) & ~15LL);
    upper.resize((blocks + 15) & ~15);
    std::fill(priority.data + count, priority.data + priority.size, 0);
    std::fill(upper.data + blocks, upper.data + upper.size, 0);
}

template <class Layout>
int EffBoardGen::measure(const Grid<char> &mines, Layout &layout) {
    Workspace &workspace = getWorkspace();
    const Topology &topology = workspace.topology;
    const int count = topology.cellCount();
    using Cell = typename Layout::Cell;

    vector<Cell> &cells = layout.cells;
    vector<typename Layout::Region> &regions = layout.regions;
    vectorPool<int> &zeros = layout.zeros, &boundary = layout.boundary;
    vectorPool<int>::vector &largest = layout.largest;
    cells.resize(count);
    std::fill_n(cells.data, count, Cell{-1, 0, 0, 0, 0});
    regions.size = zeros.data.size = boundary.data.size = 0;
    // 雷图每字节为 0 或 1，按字取出雷位，省去逐格分支。
    for (int start = 0; start < count; start += 8) {
        unsigned long long bits = 0;
        std::memcpy(&bits, mines[0] + start, std::min(8, count - start));
        while (bits) {
            const int byte = std::countr_zero(bits) / 8;
            const int index = start + (std::endian::native == std::endian::little ? byte : 7 - byte);
            cells[index].digit = -9;
            for (int j : topology.adjacent(index))
                ++cells[j].digit;
            bits &= bits - 1;
        }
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
            for (int next : topology.adjacent(zeros.data[region.offset + i])) {
                Cell &cell = cells[next];
                // 零格旁没有雷，相邻的零格也都属于同一区。
                if (cell.region == id) continue;
                cell.region = id;
                if (!cell.digit)
                    zeros.push_back(region, next);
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
        for (int j : topology.adjacent(i))
            ++cells[j].score;
    }

    // 八个方向只改变同分时的选格顺序，共用初始分数。
    for (int i = 0; i < count; ++i) {
        Cell &cell = cells[i];
        cell.score = cell.digit > 0 ? Workspace::bias + cell.score : (int)Workspace::inactive;
    }
    return minimumOpens;
}

template <bool identity, class Layout>
int EffBoardGen::simulate(Layout &layout, int direction, int threeBV) {
    using Cell = typename Layout::Cell;
    Workspace &workspace = getWorkspace();
    const Topology &topology = workspace.topology;
    vector<Cell> &cells = layout.cells;
    vector<std::uint8_t> &scores = workspace.priority, &upper = workspace.upper;
    int count = topology.cellCount(), directionBit = 1 << direction, remaining = threeBV;
    mss::size_t startRank = identity ? 0 : (mss::size_t)(direction - 1) * count;
    const vector<int> &ranks = workspace.rank, &byRank = workspace.byRank;
    const int *rank = ranks.data + startRank, *ordered = byRank.data + startRank;
    auto change = [&](int cell, int delta) {
        int order = identity ? cell : rank[cell];
        std::uint8_t &score = scores[order];
        score += delta;
        if (delta > 0) {
            std::uint8_t &maximum = upper[order / Workspace::blockSize];
            maximum = std::max(maximum, score);
        }
    };
    auto highest = [](span<const std::uint8_t> values) {
        std::uint8_t best = 0;
        for (std::uint8_t value : values)
            best = std::max(best, value);
        return best;
    };
    auto firstAtLeast = [](span<const std::uint8_t> values, int score) -> int {
        constexpr unsigned long long high = 0x8080808080808080ULL;
        const unsigned long long threshold = 0x0101010101010101ULL * score;
        for (int i = 0; i < values.size; i += 8) {
            unsigned long long packed;
            std::memcpy(&packed, values.begin() + i, sizeof(packed));
            // 各字节的高位单独承接借位，保留下来的高位对应达到分数的格。
            const unsigned long long matches = ((packed | high) - threshold) & high;
            if (matches)
                return i + (std::endian::native == std::endian::little ? std::countr_zero(matches) : std::countl_zero(matches)) / 8;
        }
        return values.size;
    };
    auto reveal = [&](int index) {
        Cell &cell = cells[index];
        std::uint8_t &opened = cell.digit ? cell.opened : layout.regions[cell.region].opened;
        if (opened & directionBit) return;
        opened |= directionBit;
        if (cell.digit && cell.adjacentRegions) {
            change(index, 1);
            return;
        }
        --remaining;
        if (cell.digit) {
            for (int next : topology.adjacent(index))
                change(next, -1);
        } else {
            for (int edge : layout.boundary.span(layout.regions[cell.region].boundary)) {
                if (cells[edge].opened & directionBit) change(edge, -1);
                cells[edge].opened |= directionBit;
            }
        }
    };
    constexpr int blockSize = Workspace::blockSize;
    const mss::size_t size = scores.size;
    const int blocks = (count - 1) / blockSize + 1;
    int clicks = 0;
    for (int order = 0; order < count; ++order)
        scores[order] = cells[identity ? order : ordered[order]].score;
    auto blockLength = [&](mss::size_t start) -> int { return std::min<mss::size_t>(blockSize, size - start); };
    for (mss::size_t start = 0; start < size; start += blockSize)
        upper[start / blockSize] = highest({scores.data + start, blockLength(start)});
    for (;;) {
        const int paddedBlocks = (blocks + 15) & ~15;
        const int best = blocks == 1 ? upper[0] : highest({upper.data, paddedBlocks});
        if (best < Workspace::bias) break;
        const int block = blocks == 1 ? 0 : firstAtLeast({upper.data, paddedBlocks}, best);
        const int start = block * blockSize;
        const int length = blockLength(start);
        const int offset = firstAtLeast({scores.data + start, length}, best);
        // 这段最高分已经下降，更新缓存的上界后重新按方向顺序选格。
        if (offset == length) {
            upper[block] = highest({scores.data + start, length});
            continue;
        }
        const int order = start + offset;
        const int index = identity ? order : ordered[order];
        scores[order] = Workspace::inactive;
        if (!(cells[index].opened & directionBit)) {
            ++clicks;
            reveal(index);
        }

        span<const int> near = topology.adjacent(index);
        for (int flag : near) {
            if (cells[flag].digit >= 0 || (cells[flag].opened & directionBit)) continue;
            cells[flag].opened |= directionBit;
            ++clicks;
            for (int next : topology.adjacent(flag))
                change(next, 1);
        }
        ++clicks;
        for (int next : near)
            if (cells[next].digit >= 0) reveal(next);
    }
    return clicks + remaining;
}

EffBoardGen::Estimate EffBoardGen::estimate(const Grid<char> &mines, Ratio target) {
    prepare(mines.rows(), mines.cols(), target);
    for (int i = 0; i < mines.rows() * mines.cols(); ++i)
        assert_(mines[0][i] == 0 || mines[0][i] == 1, "雷图只能含零或一");
    Workspace &workspace = getWorkspace();
    Workspace::Layout &layout = workspace.layout;
    int bv = measure(mines, layout);
    if (!layout.regions.size) return {bv, bv};
    int best = simulate<true>(layout, 0, bv);
    for (int i = 1; i < 8 && !target.exceeded(bv, best); ++i)
        best = std::min(best, simulate<false>(layout, i, bv));
    return {bv, best};
}

void EffBoardGen::prepareFind(int rows, int cols, int mines, U128 seed, const Config &config, Result &result) {
    assert_(rows > 0 && cols > 0 && mines >= 0 && mines < 1LL * rows * cols, "盘面尺寸或雷数无效");
    assert_(config.extraClicks >= 0, "复核余量不能为负");
    prepare(rows, cols, config.target);
    result.found = false;
    result.attempts = result.domCalls = 0;
    result.opening.clear();
    result.nextSeed = seed;
    result.mines.resize(rows, cols, 0);
}

bool EffBoardGen::tryOnce(int mines, const Config &config, Result &result) {
    Grid<char> &candidate = result.mines;
    if (result.attempts) {
        prepare(candidate.rows(), candidate.cols(), config.target);
        candidate.fill(0);
    }
    result.seed = result.nextSeed;
    Random random(result.seed.lo, result.seed.hi);
    Minefield().generate(candidate, mines, random);
    result.nextSeed = {random.next(), random.next()};
    ++result.attempts;
    Workspace &workspace = getWorkspace();
    Workspace::Layout &layout = workspace.layout;
    int bv = measure(candidate, layout);
    if (!layout.regions.size) return false;
    const Ratio target = config.target;
    int clicks = simulate<true>(layout, 0, bv);
    if (!target.reached(bv, clicks)) {
        // 首方向经验公式折算的击数为 (23 * clicks - 3 * bv - 40) / 20。
        const int budget = Scoring().budget(bv, target);
        const long long ceiling = (long long)budget + config.extraClicks;
        const long long adjusted = 23LL * clicks - 3LL * bv - 40;
        if (config.extraClicks) {
            if (clicks > ceiling && adjusted > 20 * ceiling) return false;
        } else {
            // 先取整击预算，再把余数换为二十分之一击，避免放大完整交叉乘积。
            const long long remainder = 1LL * bv * target.denominator % target.numerator;
            if (adjusted > 20LL * budget + 20 * remainder / target.numerator) return false;
        }
        for (int i = 1; i < 8 && !target.reached(bv, clicks); ++i)
            clicks = std::min(clicks, simulate<false>(layout, i, bv));
        if (!target.reached(bv, clicks)) {
            if (!config.extraClicks || clicks > ceiling) return false;
            ++result.domCalls;
            if (Dom().minimum(candidate, budget) < 0) return false;
        }
    }
    result.opening.resize(layout.largest.count);
    std::copy_n(layout.zeros.span(layout.largest).begin(), layout.largest.count, result.opening.data);
    result.found = true;
    return true;
}

} // 命名空间 mss::thrp
