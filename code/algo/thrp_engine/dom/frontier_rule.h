#pragma once

#include <algorithm>
#include <cstring>
#include "core/datastructure/bit_mask.h"

namespace mss::thrp {

// 单步结算只依赖当前接触关系和费用，不持有任一求解器的布局或临时存储。
struct FrontierRule {
    using Word = unsigned long long;

    // 各分支可用的安全邻格和待付旗数可能比整组上界更少。只收紧边界，不重复推演。
    struct Bound {
        int minSafe, minMines;
        bool take(int safe) const { return safe >= minSafe; }
        bool skip(int mines) const { return mines >= minMines; }
    };

    struct Charge {
        int delta, shared, overlap, risk, newGroups;
        bool centerGain;
    };

    // 同一个组接入规则。调用方只提供本步实际能接入、会失效、可延伸的位。
    struct Contact {
        Word attach, close, seeds, adjacent, gain;
    };

    template <class Width, class Contacts, class Emit>
    bool visit(Width width, const Word *groups, int previous, int before, Word *merged, Word *rows,
               bool skip, bool take, Charge charge, Contacts contact, Emit emit) const {
        // 选中先记一次双击和一次启动。每接入一个已存在的组就抵消一次启动，
        // 再按首次使用的旗和新覆盖的独立数字结算差额。
        int change = 1 + skip + charge.delta;
        Bound bound{};
        if (take) {
            int shared = charge.shared, overlap = charge.overlap, remaining = charge.newGroups;
            const bool centerGain = charge.centerGain;
            for (int w = 0; w < width; ++w) merged[w] = contact(w).seeds;
            for (int j = 0; j < previous; ++j) {
                const Word *group = groups + j * width;
                Word touches = 0, live = 0;
                for (int w = 0; w < width; ++w) {
                    const Contact m = contact(w);
                    touches |= group[w] & m.attach;
                    live |= group[w] & ~m.close;
                }
                if (!touches) continue;
                --change;
                remaining += live != 0;
                for (int w = 0; w < width; ++w) merged[w] |= group[w] & ~contact(w).close;
            }
            int contacts = 0;
            for (int w = 0; w < width; ++w) {
                const Contact m = contact(w);
                contacts += CountBits()(m.adjacent & ~merged[w] & ~m.gain);
                merged[w] |= m.adjacent;
            }
            // 反过来，若没有可延续的旧组，重复覆盖中心也必然省下一次启动。
            bound = {std::max(0, 1 + change - shared), std::max(0, 1 - change - overlap - std::max(-centerGain, remaining - 1))};
            take = !skip || bound.take(std::max(0, contacts - centerGain));
            skip = skip && (!take || bound.skip(charge.risk));
        }
        for (int select = !skip; select <= (int)take; ++select) {
            const int cost = before + (select ? change : 0);
            int count = 0;
            for (int j = 0; j < previous; ++j) {
                const Word *group = groups + j * width;
                Word live = 0, touches = 0;
                for (int w = 0; w < width; ++w) {
                    const Contact m = contact(w);
                    touches |= group[w] & m.attach;
                    live |= rows[count * width + w] = group[w] & ~m.close;
                }
                count += (live != 0) & (!select | (touches == 0));
            }
            if (select) {
                Word live = 0;
                for (int w = 0; w < width; ++w) live |= rows[count * width + w] = merged[w];
                if (live) ++count;
            } else {
                for (int w = 0; w < width; ++w)
                    for (Word bits = contact(w).seeds; bits; bits &= bits - 1) {
                        std::fill_n(rows + count * width, width, 0);
                        rows[count++ * width + w] = bits & -bits;
                    }
            }
            if (!emit(rows, cost, count, select != 0, take && skip ? bound : Bound{}))
                return false;
        }
        return true;
    }

    template <class Width>
    bool dominates(Width width, const Word *x, const Word *y, int groupsA, int groupsB, int gap) const {
        // 可达集合相同时，右侧每组至少与左侧一组相交，合并损失至少为右侧多出的组数。
        // 调用前已扣除掩码差额并检查组数差。
        if (groupsA <= 1 || groupsB <= 1) return true;
        const unsigned long long *left = x + 2 * width, *right = y + 2 * width;
        if (groupsA == groupsB && !std::memcmp(left, right, groupsA * width * sizeof(unsigned long long))) return true;
        // 拆分 b 的组不会减少以后能获得的合并次数。反过来，a 的一个组
        // 同时承接 b 的 k 个组时，最多损失 k-1 次合并。
        for (int i = 0; i < groupsA; ++i) {
            int contacts = 0;
            for (int j = 0; j < groupsB; ++j) {
                unsigned long long overlap = 0;
                for (int w = 0; w < width; ++w) overlap |= left[i * width + w] & right[j * width + w];
                contacts += overlap != 0;
            }
            gap -= std::max(0, contacts - 1);
            if (gap < 0) return false;
        }
        return true;
    }
};

} // 命名空间 mss::thrp
