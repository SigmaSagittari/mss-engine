#include "algo/thrp_engine/board_gen/eff_board_gen.h"

#include <algorithm>
#include <bit>
#include <cstring>

#include "algo/thrp_engine/base/scoring.h"
#include "algo/thrp_engine/base/topology.h"
#include "algo/thrp_engine/board_gen/beginner.h"
#include "algo/thrp_engine/board_gen/expert.h"
#include "algo/thrp_engine/board_gen/intermediate.h"
#include "algo/thrp_engine/dom/dom_solver.h"
#include "core/algorithm/rng.h"
#include "core/assert.h"
#include "core/compiler.h"
#include "core/datastructure/vector_pool.h"

namespace mss::thrp {

// 每盘从独立的 128 位起点展开 xoshiro256++。续搜、分批和取消后重试只需保存该起点。
struct EffBoardGen::Draw {
    unsigned long long a, b, c, d;

    Draw(U128 seed) : a(splitmix64(seed.lo)), b(splitmix64(seed.hi)),
        c(splitmix64(seed.lo + 0x9e3779b97f4a7c15ULL)), d(splitmix64(seed.hi + 0xd1b54a32d192ed03ULL)) {}

    unsigned long long next() {
        const unsigned long long value = std::rotl(a + d, 23) + a;
        const unsigned long long shift = b << 17;
        c ^= a;
        d ^= b;
        b ^= c;
        a ^= d;
        c ^= shift;
        d = std::rotl(d, 45);
        return value;
    }

    void deal(Grid<char> &grid, int mines) {
        // Floyd 抽样。每轮增加一个候选格，抽到已有雷时改选本轮新格。
        const unsigned count = grid.rows() * grid.cols();
        for (unsigned n = count - mines + 1; n <= count; ++n) {
            // 乘积高半部映射到 [0,n)，舍去多出来的低端余数，保证各格等概率。
            unsigned long long product = (unsigned)next() * (unsigned long long)n;
            while ((unsigned)product < n && (unsigned)product < (0U - n) % n)
                product = (unsigned)next() * (unsigned long long)n;
            unsigned cell = product >> 32;
            grid[0][grid[0][cell] ? n - 1 : cell] = 1;
        }
    }

    void deal(Beginner::Board &board) {
        // 每个随机数给六次落点。972 是 81 的整倍数，越界及重雷重抽。
        int left = 10;
        while (left) {
            unsigned long long bits = next();
            for (int j = 0; j < 6; ++j, bits >>= 10) {
                unsigned value = bits & 1023;
                if (value >= 972) continue;
                unsigned cell = value % 81;
                unsigned long long bit = 1ULL << (cell & 63);
                unsigned long long &word = board.mines[cell >> 6];
                if (word & bit) continue;
                word |= bit;
                if (!--left) break;
            }
        }
    }

    void deal(Intermediate::Board &board) {
        unsigned long long *mines = board.mines;
        std::fill_n(mines, 4, 0);
        // 每个字节均匀指定一格。先落满 40 次，再按不同雷位的个数补齐重复的位置。
        for (int i = 0; i < 5; ++i) {
            unsigned long long bits = next();
            for (int j = 0; j < 8; ++j, bits >>= 8)
                mines[(bits >> 6) & 3] |= 1ULL << (bits & 63);
        }
        int left = 40;
        for (unsigned long long word : board.mines) left -= std::popcount(word);
        while (left) {
            unsigned long long bits = next();
            for (int j = 0; j < 8; ++j, bits >>= 8) {
                unsigned long long &word = mines[(bits >> 6) & 3];
                unsigned long long bit = 1ULL << (bits & 63);
                if (word & bit) continue;
                word |= bit;
                if (!--left) break;
            }
        }
    }

    void deal(Expert::Board &board) {
        std::fill_n(board.mines, 16, 0);
        // 每次取九位。四位行号，五位列号，舍去 30、31 列和重复位置。
        int left = 99;
        while (left) {
            unsigned long long bits = next();
            for (int j = 0; j < 7; ++j, bits >>= 9) {
                int col = bits & 31;
                if (col >= 30) continue;
                unsigned &row = board.mines[(bits >> 5) & 15];
                unsigned bit = 1U << col;
                if (row & bit) continue;
                row |= bit;
                if (!--left) break;
            }
        }
    }
};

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
    assert_(config.target.numerator > 0 && config.target.denominator > 0, "效率门槛须为有限正数");
    result.found = false;
    result.threeBV = 0;
    result.dom = -1;
    result.attempts = result.domCalls = 0;
    result.opening.clear();
    result.nextSeed = seed;
}

bool EffBoardGen::intermediate(const Config &config, Result &result) {
    Intermediate::Board board;
    Draw draw(result.seed);
    draw.deal(board);
    result.nextSeed = {draw.next(), draw.next()};
    int budget;
    Intermediate solver;
    Intermediate::Verdict verdict = solver.screen(board, config.target, budget);
    if (verdict == Intermediate::Verdict::Reject) return false;
    if (verdict == Intermediate::Verdict::Verify) {
        if (!config.extraClicks) return false;
        ++result.domCalls;
        result.dom = Dom().minimum16(board.mines, board.zeros, board.isolated, board.zeroId, budget);
        if (result.dom < 0) return false;
    }
    result.mines.resize(16, 16, 0);
    for (int i = 0; i < 4; ++i)
        for (unsigned long long bits = board.mines[i]; bits; bits &= bits - 1)
            result.mines[0][i * 64 + std::countr_zero(bits)] = 1;
    solver.opening(board, result.opening);
    result.threeBV = board.threeBV;
    result.found = true;
    return true;
}

bool EffBoardGen::tryOnce(int rows, int cols, int mines, const Config &config, Result &result) {
    result.seed = result.nextSeed;
    ++result.attempts;
    const Ratio target = config.target;
    const bool middle = rows == 16 && cols == 16 && mines == 40;
    if (middle && target >= Ratio(8, 5)) return intermediate(config, result);

    Draw draw(result.seed);
    if (rows == 9 && cols == 9 && mines == 10) {
        Beginner::Board small;
        draw.deal(small);
        result.nextSeed = {draw.next(), draw.next()};
        return Beginner().solve(small, config, result);
    }
    const bool expert = rows == 16 && cols == 30 && mines == 99 && target >= Ratio(13, 10);
    Expert::Board board;
    Grid<char> &candidate = result.mines;
    if (expert) {
        draw.deal(board);
        result.nextSeed = {draw.next(), draw.next()};
        if (!Expert().screen(board, target)) return false;
        if (candidate.rows() != rows || candidate.cols() != cols) candidate.resize(rows, cols, 0);
        for (int i = 0; i < 16; ++i)
            for (int j = 0; j < 30; ++j) candidate[i][j] = (board.mines[i] >> j) & 1;
    } else {
        candidate.resize(rows, cols, 0);
        draw.deal(candidate, mines);
        result.nextSeed = {draw.next(), draw.next()};
    }
    prepare(rows, cols, target);
    Workspace &workspace = getWorkspace();
    Workspace::Layout &layout = workspace.layout;
    int bv = measure(candidate, layout);
    if (!layout.regions.size) {
        // 小尺寸或高雷密度可能根本没有零格。逐格单开就能达到 100%，没有可提示的零区。
        if (!target.reached(bv, bv)) return false;
        result.threeBV = bv;
        result.found = true;
        return true;
    }
    int clicks = simulate<true>(layout, 0, bv);
    if (!target.reached(bv, clicks)) {
        // 首方向经验公式折算的击数为 (23 * clicks - 3 * bv - 40) / 20。
        const int budget = Scoring().budget(bv, target);
        // 中级低于首个标定门槛时，勾选复核就逐盘验证，不套用旧的固定余量。
        const bool checkAll = middle && config.extraClicks;
        const int margin = expert ? 9 : config.extraClicks;
        const long long ceiling = (long long)budget + margin;
        const long long adjusted = 23LL * clicks - 3LL * bv - 40;
        if (margin) {
            if (!checkAll && clicks > ceiling && adjusted > 20 * ceiling) return false;
        } else {
            // 先取整击预算，再把余数换为二十分之一击，避免放大完整交叉乘积。
            const long long remainder = 1LL * bv * target.denominator % target.numerator;
            if (adjusted > 20LL * budget + 20 * remainder / target.numerator) return false;
        }
        const vector<std::uint8_t> &priority = workspace.priority;
        const vector<int> &order = workspace.byRank;
        auto remember = [&](int direction) {
            // 停用分数从 32 起，未选数字即使扣完邻格也高于 48。
            board.count = 0;
            for (int i = 0; i < 480; ++i) {
                if (priority[i] >= 48) continue;
                int cell = direction ? order[(direction - 1) * 480 + i] : i;
                if (layout.cells[cell].digit > 0) board.centres[board.count++] = (unsigned short)cell;
            }
        };
        int first = clicks, sum = clicks;
        if (expert) remember(0);
        for (int i = 1; i < 8 && clicks > budget; ++i) {
            int cost = simulate<false>(layout, i, bv);
            if (expert) {
                sum += cost;
                if (cost < clicks) remember(i);
            }
            clicks = std::min(clicks, cost);
        }
        if (!checkAll && clicks > ceiling) return false;
        bool verify = clicks > budget;
        if (expert && verify) {
            Expert::Decision decision = Expert().refine(board, bv, first, clicks, sum, budget);
            if (decision == Expert::Decision::Reject) return false;
            verify = decision == Expert::Decision::Verify;
        }
        if (verify) {
            if (!config.extraClicks) return false;
            ++result.domCalls;
            result.dom = Dom().minimum(candidate, budget);
            if (result.dom < 0) return false;
        }
    }
    result.threeBV = bv;
    result.opening.resize(layout.largest.count);
    std::copy_n(layout.zeros.span(layout.largest).begin(), layout.largest.count, result.opening.data);
    result.found = true;
    return true;
}

} // 命名空间 mss::thrp
