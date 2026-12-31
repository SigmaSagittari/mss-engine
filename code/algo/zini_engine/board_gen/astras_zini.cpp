#include "algo/zini_engine/board_gen/astras_zini.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <type_traits>
#if defined(__BMI2__) || defined(__AVX512VPOPCNTDQ__)
#include <immintrin.h>
#endif

#include "algo/zini_engine/base/scoring.h"
#include "core/algorithm/count_bits.h"
#include "core/assert.h"
#include "core/compiler.h"
#include "core/datastructure/vector.h"

namespace mss::zini {

struct Astras_zini::Workspace {
    using Word = std::uint64_t;
    struct Run {
        int index;
        Word bits;
    };
    struct Mine {
        int index, shift;
        unsigned safe, bombs;
    };
    // 危险：为免每盘重复清零，搜索前覆盖各行，数连通块前再复制到 left。
    vector<Word> field, mine, zero, active, best, left;
    vector<Mine> mines;
    vector<Run> queue;
};

MSS_NOINLINE Astras_zini::Workspace &Astras_zini::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

// 我们把中心放在 5×5 的内圈。这样中心集合、覆盖范围和未付旗费都能用一个整数表示。
// 前 48 项用于绕雷选择，前 64 项用于绕数字重选，平移窗口时还考虑其余三中心组合。
struct Astras_zini::Table {
    alignas(64) unsigned centre[144], cover[144];
    alignas(64) int cost[144];

    // 标量版按可选的九格查表。每种形状只在建表时排除不能双击的中心。
#ifndef __AVX512VPOPCNTDQ__
    int begin[513];
    vector<unsigned char> allowed;
#endif

    Table() : centre{}, cover{}, cost{} {
        auto spread = [](unsigned set) -> unsigned {
#ifdef __BMI2__
            return (unsigned)_pdep_u64(set, 0x739c0);
#else
            return ((set & 7) << 6) | ((set & 56) << 8) | ((set & 448) << 10);
#endif
        };
        int count = 0;
        auto add = [&](unsigned set) {
            const unsigned bits = spread(set);
            const unsigned row = bits | (bits << 1) | (bits >> 1);
            centre[count] = bits;
            cover[count] = row | (row << 5) | (row >> 5);
            cost[count] = 255 - count - 256 * std::popcount(set);
            ++count;
        };
        auto adjacent = [](unsigned s) {
            const unsigned right = s & 0x1b6;
            return (s & (s >> 3)) || (right & ((s << 1) | (s << 4) | (s >> 2)));
        };
        for (unsigned s = 1; s < 512; s <<= 1) add(s);
        for (int n : {2, 3})
            for (unsigned s = 1; s < 512; ++s)
                if (std::popcount(s) == n && !adjacent(s)) add(s);
        for (int middle : {0, 16})
            for (unsigned s = 1; s < 512; ++s)
                if (std::popcount(s) == 2 && (s & 16) == (unsigned)middle && adjacent(s)) add(s);
        add(0x145); // 四个角可以一起覆盖外围，且只需为中间的雷插一次旗。
        for (unsigned s = 1; s < 512; ++s)
            if (std::popcount(s) == 3 && adjacent(s)) add(s);
#ifndef __AVX512VPOPCNTDQ__
        for (unsigned s = 0; s < 512; ++s) {
            unsigned forbid = ~spread(s);
            begin[s] = (int)allowed.size;
            for (int k = 0; k < count; ++k) {
                if (centre[k] & forbid) continue;
                allowed.push_back((unsigned char)k);
            }
        }
        begin[512] = (int)allowed.size;
#endif
        // 最后一组补齐到 16 项，填充项永远不会比空集合好。
        for (; count < 144; ++count) cost[count] = -100000;
    }
};

const Astras_zini::Table &Astras_zini::getTable() {
    static const Table table;
    return table;
}

Astras_zini::Result Astras_zini::solve(const Grid<char> &mines, Ratio target, int extraClicks, bool strict) {
    if (mines.cols() <= 56) return search<false>(mines.rows(), mines.cols(), mines, target, extraClicks, strict);
    return search<true>(mines.rows(), mines.cols(), mines, target, extraClicks, strict);
}

Astras_zini::Result Astras_zini::solve(int cols, span<const unsigned> mines, Ratio target, int extraClicks, bool strict) {
    return search<false>(mines.size, cols, mines, target, extraClicks, strict);
}

int Astras_zini::solve(int cols, span<const unsigned> mines, int threeBV, int budget, int extraClicks) {
    return search<false>(mines.size, cols, mines, Result{threeBV, threeBV, budget}, extraClicks, false).clicks;
}

template <bool Wide, class Layout, class Goal>
Astras_zini::Result Astras_zini::search(int rows, int cols, const Layout &layout, Goal goal, int extraClicks, bool strict) {
    assert_(rows > 0 && cols > 0 && extraClicks >= 0, "盘面尺寸或额外击数无效");
    using Word = Workspace::Word;
    auto readRow = [&](int y, int x, int width) -> Word {
        if constexpr (std::is_same_v<Layout, Grid<char>>) {
            Word bits = 0;
            for (int j = 0; j < width; ++j) bits |= (Word)layout[y][x + j] << j;
            return bits;
        } else return layout[y];
    };
    if constexpr (std::is_same_v<Layout, span<const unsigned>>) assert_(cols <= 32, "行位图最多支持 32 列");
    Workspace &workspace = getWorkspace();
    vector<Word> &field = workspace.field, &mine = workspace.mine, &zero = workspace.zero;
    vector<Word> &active = workspace.active, &best = workspace.best, &left = workspace.left;
    vector<Workspace::Run> &queue = workspace.queue;
    vector<Workspace::Mine> &mines = workspace.mines;
    const Table &table = getTable();

    // 每字中间 56 位存本段，两边各借四位看相邻段。宽盘只在读写边界时拼接，中心和旗都只算一次。
    const int blocks = Wide ? (cols + 55) / 56 : 1, stride = Wide ? blocks + 2 : 1;
    const int first = 4 * stride + Wide, size = (rows + 8) * stride;
    for (vector<Word> *v : {&field, &mine, &zero}) {
        v->resize(size);
        std::fill_n(v->data, size, 0);
    }
    for (int y = 0; y < rows; ++y)
        for (int j = 0; j < blocks; ++j) {
            const int i = first + y * stride + j, x = 56 * j;
            const int width = std::min(56, cols - x);
            field[i] = ((1ULL << width) - 1) << 4;
            mine[i] = (readRow(y, x, width) << 4) & field[i];
        }
    auto read = [](const Word *p) {
        if constexpr (Wide) return *p | (p[-1] >> 56) | (p[1] << 56);
        else return *p;
    };
    auto expand = [&](const Word *p) {
        Word line = read(p - stride) | read(p) | read(p + stride);
        return line | (line << 1) | (line >> 1);
    };
    for (int i = first; i < first + rows * stride - 2 * Wide; ++i)
        zero[i] = field[i] & ~expand(mine.data + i);

    // 把零格和双击中心连起来，每个八连通块只需单开一次。队列中一次扩展同一行的连续格。
    auto clicks = [&] {
        left = active;
        int groups = 0;
        auto push = [&](int i, Word mask) {
            Word found = left[i] & mask;
            if (found) {
                left[i] ^= found;
                queue.push_back({i, found});
            }
        };
        for (int start = first; start < first + rows * stride; ++start)
            while (left[start]) {
                ++groups;
                queue.clear();
                push(start, left[start] & (0ULL - left[start]));
                for (int k = 0; k < queue.size; ++k) {
                    const int i = queue[k].index;
                    Word run = queue[k].bits;
                    while (Word more = left[i] & ((run << 1) | (run >> 1))) {
                        left[i] ^= more;
                        run |= more;
                    }
                    Word near = run | (run << 1) | (run >> 1);
                    push(i - stride, near);
                    push(i + stride, near);
                    if constexpr (Wide)
                        for (int j : {i - stride, i, i + stride}) {
                            push(j - 1, near << 56);
                            push(j + 1, near >> 56);
                        }
                }
            }
        // 再加上双击次数、旗数和未覆盖的安全格数。
        int total = groups;
        for (int i = first; i < first + rows * stride - 2 * Wide; ++i) {
            Word covered = expand(active.data + i);
            total += std::popcount(active[i] ^ zero[i]) + std::popcount(field[i] & (mine[i] ^ ~covered));
        }
        return total;
    };
    active = zero;
    // 还没有选中心时，这个公式正好是零区数加孤立数字数，也就是 3BV。
    Result result;
    if constexpr (std::is_same_v<Goal, Ratio>) {
        assert_(goal.numerator > 0 && goal.denominator > 0, "效率门槛须为有限正数");
        const int bv = clicks();
        int limit = Scoring().budget(bv, goal);
        if (strict && !goal.exceeded(bv, limit)) --limit;
        result = {bv, bv, limit};
    } else result = goal;
    const int budget = result.budget;
    // 以待重选的中心为原点取 7×7。外圈告诉我们哪几格已被窗口外的中心覆盖。
    auto window = [&](const Word *p, int shift) {
        auto row = [&](int y) { return (read(p + y * stride) >> shift) & 127; };
        return row(-3) | (row(-2) << 7) | (row(-1) << 14) | (row(0) << 21) |
               (row(1) << 28) | (row(2) << 35) | (row(3) << 42);
    };
    auto inner = [](Word a) -> unsigned {
#ifdef __BMI2__
        return (unsigned)_pext_u64(a, 0x1f3e7cf9f00ULL);
#else
        return (unsigned)(((a >> 8) & 31) | ((a >> 10) & 992) | ((a >> 12) & 31744) |
                          ((a >> 14) & 1015808) | ((a >> 16) & 32505856));
#endif
    };
    auto area = [&](int i, int shift) {
        unsigned bombs = inner(window(mine.data + i, shift));
        return Workspace::Mine{i, shift, inner(window(field.data + i, shift)) ^ bombs, bombs};
    };
    // 收回内圈原来的中心，比较各组中心能省多少击。共享的旗只扣一次。
    // 欧拉数加单格孔洞只用来估计能合并几条链，签收前总要重新数整盘的连通块。
    auto choose = [&](Workspace::Mine patch, int limit, int need, int tie, bool keepZero) {
        const int i = patch.index, shift = patch.shift;
        constexpr Word middle = (7ULL | (7ULL << 7) | (7ULL << 14)) << 16;
        Word a = window(active.data + i, shift);
        Word old = a & middle;
        if (keepZero) old &= ~window(zero.data + i, shift);
        a ^= old;
        const Word h = a | (a << 1) | (a >> 1);
        const unsigned fresh = ~inner(h | (h << 7) | (h >> 7)), fixed = inner(a), prev = inner(old);
        const unsigned safe = patch.safe & fresh, due = patch.bombs & fresh, forbid = ~patch.safe | fixed;
        if (!prev && !safe) return;
        auto score = [&](unsigned centre, unsigned cover) {
            unsigned s = fixed | centre, up = s | (s >> 5);
            unsigned hole = ~s & (s << 1) & (s >> 1) & (s << 5) & (s >> 5) & 0x739c0;
            // 覆盖占 25 位，横向间隙占 24 位，内圈孔洞只占原位 6..18。
            // 分别拼起加项和减项，标量评分每个候选只数两次置位。
            const Word gain = (cover & safe) | ((Word)(~s & (s >> 1)) << 25);
            const Word cost = (cover & due) | ((Word)(~up & (up >> 1)) << 25) | ((Word)hole << 43);
            return CountBits()(gain) - CountBits()(cost);
        };
        int base = score(0, 0), current = base + need;
        if (prev) {
            unsigned row = prev | (prev << 1) | (prev >> 1);
            current = score(prev, row | (row << 5) | (row >> 5)) - std::popcount(prev) + (need > 0);
        }
        // 高位比较省下的击数，低八位只用来改变平局时的优先顺序。
        int top = -100000;
#ifdef __AVX512VPOPCNTDQ__
        auto fill = [](int n) { return _mm512_set1_epi32(n); };
        auto gaps = [](__m512i x) {
            return _mm512_popcnt_epi32(_mm512_maskz_andnot_epi32(65535, x, _mm512_maskz_srli_epi32(65535, x, 1)));
        };
        auto pair = [](__m512i x, int d) {
            return _mm512_maskz_srli_epi32(65535, x, d) & _mm512_maskz_slli_epi32(65535, x, d);
        };
        __m512i high = fill(top);
        for (int k = 0; k < limit; k += 16) {
            __m512i c = _mm512_loadu_si512(table.centre + k), cover = _mm512_loadu_si512(table.cover + k);
            __m512i s = c | fill(fixed), up = s | _mm512_maskz_srli_epi32(65535, s, 5);
            __m512i hole = ~s & pair(s, 1) & pair(s, 5) & fill(0x739c0);
            __m512i gain = _mm512_sub_epi32(_mm512_popcnt_epi32(cover & fill(safe)), _mm512_popcnt_epi32(cover & fill(due)));
            gain = _mm512_add_epi32(gain, _mm512_sub_epi32(gaps(s), gaps(up)));
            gain = _mm512_sub_epi32(gain, _mm512_popcnt_epi32(hole));
            __m512i key = _mm512_add_epi32(_mm512_maskz_slli_epi32(65535, gain, 8), _mm512_loadu_si512(table.cost + k)) ^ fill(tie);
            high = _mm512_mask_max_epi32(high, _mm512_testn_epi32_mask(c, fill(forbid)), high, key);
        }
        top = _mm512_reduce_max_epi32(high);
#else
#ifdef __BMI2__
        const unsigned valid = (unsigned)_pext_u64(~forbid, 0x739c0);
#else
        const unsigned valid = ~((forbid >> 6 & 7) | (forbid >> 8 & 56) | (forbid >> 10 & 448)) & 511;
#endif
        for (int j = table.begin[valid]; j < table.begin[valid + 1]; ++j) {
            const int k = table.allowed[j];
            if (k >= limit) break;
            int key = score(table.centre[k], table.cover[k]) * 256 + table.cost[k];
            top = std::max(top, key ^ tie);
        }
#endif
        if (current > base && top < current * 256) return;
        unsigned next = top < (base + 1) * 256 ? 0 : table.centre[255 - ((top ^ tie) & 255)];
        if (next == prev) return;
        for (int y = -1; y <= 1; ++y) {
            Word change = (Word)(((next ^ prev) >> (11 + y * 5)) & 7) << (shift + 2);
            Word *p = active.data + i + y * stride;
            if constexpr (Wide) {
                p[-1] ^= (change & 15) << 56;
                p[1] ^= (change >> 60) << 4;
                change &= 0x0ffffffffffffff0ULL;
            }
            *p ^= change;
        }
    };
    auto refine = [&] {
        mines.clear();
        for (int i = first; i < first + rows * stride - 2 * Wide; ++i)
            for (Word m = mine[i]; m; m &= m - 1) mines.push_back(area(i, std::countr_zero(m) - 3));
        // 先正反各看一遍所有雷。每轮再绕现有中心重选，允许平局换位，给下一颗雷留下新选择。
        for (int j = 0; j < mines.size; ++j) choose(mines[j], 48, 3, 0, false);
        for (int j = (int)mines.size - 1; j >= 0; --j) choose(mines[j], 48, 1, 0, false);
        for (int pass = 0; ; ++pass) {
            int value = clicks();
            if (value < result.clicks) {
                result.clicks = value;
                if (result.clicks <= budget) return;
                best = active;
            } else if (!pass) best = zero;
            if (!pass && result.clicks - budget > extraClicks + 6LL + mines.size / 8) return;
            if (pass == 5) break;
            int tie = (pass * 23) & 255;
            for (int row = 0; row < rows; ++row) {
                int start = first + (pass & 1 ? row : rows - 1 - row) * stride;
                for (int i = start; i < start + blocks; ++i)
                    for (Word todo = active[i] ^ zero[i]; todo; todo &= todo - 1)
                        if (active[i] & (todo & (0ULL - todo))) choose(area(i, std::countr_zero(todo) - 3), 64, 0, tie, true);
            }
            for (int j = 0; j < mines.size; ++j)
                choose(mines[pass & 1 ? mines.size - 1 - j : j], 48, 0, tie, false);
        }
        // 平移 3×3 窗口，把原来分属不同雷的中心放在一起重选，尝试接通两条链。
        if (result.clicks - budget > extraClicks + 2LL + mines.size / 30) return;
        active = best;
        for (int pass = 0; pass < 41; ++pass) {
            for (int y = 1 - pass % 3; y <= rows; y += 3)
                for (int x = 1 - (pass + pass / 3) % 3; x <= cols; x += 3) {
                    int j = Wide ? std::clamp(x, 0, cols - 1) / 56 : 0;
                    choose(area(first + y * stride + j, x - j * 56 + 1), 144, 0, pass % 4 == 1 ? 255 : 0, true);
                }
            if (pass % 4) continue;
            result.clicks = std::min(result.clicks, clicks());
            if (result.clicks <= budget) return;
            // 九种对齐方式都试过后，只给仍接近预算的盘继续做替换。
            if (pass == 8 && result.clicks - budget > extraClicks + 1LL + mines.size / 40) return;
        }
    };
    if (result.clicks > budget) refine();
    return result;
}

} // 命名空间 mss::zini
