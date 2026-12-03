#include "algo/winrate_engine/bruteforce/bruteforce_multimask.h"

#include <algorithm>
#include <atomic>
#include <deque>
#include <cstring>
#include <limits>
#include <mutex>
#ifndef __EMSCRIPTEN__
#include <thread>
#endif

#include "core/compiler.h"
#include "core/datastructure/bit_mask.h"
#include "core/datastructure/grid.h"
#include "core/datastructure/vector_pool.h"

namespace mss::winrate {

struct BruteForceMultimask::Workspace {
    using SafeGroup = vectorPool<int>::vector;

    // 按揭示值分桶时，一个桶在 groups 里的下标和方案数。
    struct RevealGroup {
        int reveal;
        int count;
    };

    struct Layer {
        // 当前候选的踩雷布局数、尝试顺序，以及按揭出数字分桶后的布局列表。
        vector<int> deaths;
        vector<int> order;
        vector<int> groups[9];
        vector<RevealGroup> groupList;
        vector<int> safeGroupIds;
        vector<int> safeGroupSizes;
        // 当前递归帧所有安全组的 布局编号拼接；每次分组前清空，切片只在本帧内有效。
        vectorPool<int> safeGroupConfigs;
        // 每个安全组是 safeGroupConfigs 的切片，按组大小降序处理。
        vector<SafeGroup> safeGroupList;
    };

    // 一个线程的递归临时内存；每个深度一份 Layer，缓存内容只在本次 solve 有效。
    struct Scratch {
        Scratch();
        Layer &layer(int depth);

        // 递归时持有 Layer&，用 deque 保证新增层不搬动已有层。
        std::deque<Layer> layers;
        FlatHashTable<U128, int, U128Hash> safeGroupTable;
        BruteForceType::Cache cache;
#ifndef __EMSCRIPTEN__
        std::thread thread;
#endif
        // Java-lite 排序的固定容量计数，不随递归深度分配。
        int javaLiteMineCounts[9][bitMask<8>::kBitCount];
        int javaLiteGroupSizes[9];
        int smallGroupCounts[9 * 9 * 9];
        vector<int> smallGroupKeys;
        vector<int> smallGroupConfigKeys;
    };

    struct CacheShard {
        std::mutex mutex;
    };

    // 根并行线程共享的缓存；按键分片加锁，避免所有子问题争用同一把锁。
    struct ParallelCache {
        CacheShard shards[256];
        FlatHashTable<U128, int, U128Hash> storage[256];
        void reset();
        int find(const U128 &key);
        void store(const U128 &key, int value);
    };

    // 本次求解借用工作编号的缓冲。跨线程共用时另接分片缓存。
    struct Worker {
        Scratch &scratch;
        // 非空表示当前参与根并行，count 足够大的子问题走共享缓存。
        ParallelCache *sharedCache;

        Worker(Scratch &scratch, ParallelCache *sharedCache);
    };

    // 工作线程临时区只增不减，保留各线程的分组容量；Worker 的状态只在 solve 内存活。
    std::deque<Scratch> workers;
    ParallelCache parallelCache;
    vector<bitMask<1>> mineMasks1;
    vector<bitMask<2>> mineMasks2;
    vector<bitMask<4>> mineMasks4;
    vector<bitMask<8>> mineMasks8;

    template <typename Mask> vector<Mask> &masks() {
        if constexpr (Mask::kWordCount == 1) return mineMasks1;
        else if constexpr (Mask::kWordCount == 2) return mineMasks2;
        else if constexpr (Mask::kWordCount == 4) return mineMasks4;
        else return mineMasks8;
    }
    // 不同掩码位宽共用二维表的存储容量。
    Grid<unsigned long long> mineByteWords;
    Grid<unsigned char> reveals;
    vector<int> configIds;
    // 根并行时的候选顺序和各 worker 的上界、节点数。
    vector<int> order;
    vector<int> deaths;
    vector<int> uppers;
    vector<long long> nodes;
};

MSS_NOINLINE BruteForceMultimask::Workspace &BruteForceMultimask::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

BruteForceMultimask::Workspace::Worker::Worker(Scratch &scratch, ParallelCache *sharedCache)
    : scratch(scratch), sharedCache(sharedCache) {
    scratch.cache.values.clear();
}

template <typename Mask> struct BruteForceMultimask::Kernel {
    // Java-lite 重排和根并行各有启用下限，小分支缓存留在线程本地。
    static constexpr int javaLiteConfigThreshold = 10000;
    static constexpr int parallelConfigThreshold = 4096;
    static constexpr int sharedConfigThreshold = 32;

    struct MaskLayout {
        vector<Mask> &mineMaskByConfig;
        Grid<unsigned long long> &mineByteWordsByConfig;
        Grid<unsigned char> &revealByConfig;

        MaskLayout(vector<Mask> &mineMaskByConfig, Grid<unsigned long long> &mineByteWordsByConfig, Grid<unsigned char> &revealByConfig) : mineMaskByConfig(mineMaskByConfig), mineByteWordsByConfig(mineByteWordsByConfig), revealByConfig(revealByConfig) {}
    };

    struct MaskPosition {
        const BruteForceType::Layouts &layouts;
        const MaskLayout &layout;
        Mask unopenedCandidates;
        long long nodes;

        MaskPosition(const BruteForceType::Layouts &layouts, const MaskLayout &layout, const Mask &unopened) : layouts(layouts), layout(layout), unopenedCandidates(unopened), nodes(0) {}
    };

    void solveWidth(const BruteForceType::Layouts &layouts, bool scoreAll,
                    int threads, BruteForceType::Result &result, [[maybe_unused]] bool allowParallel);
    void solveWidthParallel(const BruteForceType::Layouts &layouts, bool scoreAll,
                            int threads, BruteForceType::Result &result);

    void buildLayout(const BruteForceType::Layouts &layouts, MaskLayout &layout);
    int groupByReveal(const MaskPosition &session, const int *configs, int start, int count, int candidate, vector<int> *groups);
    int javaLiteScore(const MaskPosition &session, const int *configs, int start, int count, int candidate, Workspace::Worker &worker);
    vector<int> &orderCandidates(const MaskPosition &session, const int *configs, int start, int count, int depth, Workspace::Worker &worker);
    void writeFirstSafeMove(const MaskPosition &session, int config, BruteForceType::Result &result);
    template <bool Small>
    void groupSafeConfigs(const MaskPosition &session, const int *configs, int start, int count, const Mask &safeMask, Workspace::Layer &layer, Workspace::Worker &worker);
    template <bool All, bool IsRoot>
    int solve(MaskPosition &session, const int *configs, int start, int count, int need, int depth, Workspace::Worker &worker, BruteForceType::Result &result);
};

template <typename Mask> void BruteForceMultimask::Kernel<Mask>::buildLayout(const BruteForceType::Layouts &layouts, MaskLayout &layout) {
    const int count = layouts.count();
    layout.mineMaskByConfig.resize(count);
    layout.mineByteWordsByConfig.resize(count, Mask::kBitCount / 8, 0);
    // 只读实际候选列，每列都会在本次填表时覆盖。
    if (layout.revealByConfig.rows() != count || layout.revealByConfig.cols() != Mask::kBitCount)
        layout.revealByConfig.resize(count, Mask::kBitCount, 0);
    for (int config = 0; config < count; ++config) {
        Mask mask;
        unsigned long long *words = layout.mineByteWordsByConfig[config];
        for (int candidate : layouts.mines(config)) {
            mask.set(candidate);
            words[candidate / 8] |= 1ULL << (8 * (candidate % 8));
        }
        layout.mineMaskByConfig[config] = mask;
        unsigned char *reveals = layout.revealByConfig[config];
        for (int candidate = 0; candidate < layouts.candidateCount(); ++candidate) {
            if (mask.test(candidate)) {
                reveals[candidate] = 9;
                continue;
            }
            const BruteForceType::Layouts::Candidate &current = layouts.candidates.data[candidate];
            int value = current.fixedMines;
            for (int i = 0; i < current.neighborCount; ++i)
                value += mask.test(layouts.neighbors[current.neighborFirst + i]);
            reveals[candidate] = value;
        }
    }
}

template <typename Mask> int BruteForceMultimask::Kernel<Mask>::groupByReveal(const MaskPosition &session, const int *configs, int start, int count, int candidate, vector<int> *groups) {
    const Grid<unsigned char>::FixedView<Mask::kBitCount> revealByConfig(session.layout.revealByConfig);
    int groupCount = 0;
    for (int i = start; i < start + count; ++i) {
        const int config = configs[i];
        const int reveal = revealByConfig[config][candidate];
        if (reveal == 9)
            continue;
        if (groups[reveal].size == 0)
            ++groupCount;
        groups[reveal].push_back(config);
    }
    return groupCount;
}

template <typename Mask> int BruteForceMultimask::Kernel<Mask>::javaLiteScore(const MaskPosition &session, const int *configs, int start, int count, int candidate, Workspace::Worker &worker) {
    const Grid<unsigned char>::FixedView<Mask::kBitCount> revealByConfig(session.layout.revealByConfig);
    int (&mineCounts)[9][bitMask<8>::kBitCount] = worker.scratch.javaLiteMineCounts;
    int (&groupSizes)[9] = worker.scratch.javaLiteGroupSizes;
    for (int reveal = 0; reveal < 9; ++reveal)
        std::fill(mineCounts[reveal], mineCounts[reveal] + session.layouts.candidateCount(), 0);
    std::fill(groupSizes, groupSizes + 9, 0);
    Mask remaining = session.unopenedCandidates;
    remaining.reset(candidate);
    for (int i = start; i < start + count; ++i) {
        const int config = configs[i];
        const int reveal = revealByConfig[config][candidate];
        if (reveal == 9)
            continue;
        const Mask &mines = session.layout.mineMaskByConfig.data[config];
        ++groupSizes[reveal];
        Mask nextMines = mines;
        nextMines &= remaining;
        nextMines.forEachSetBit([&](int next) {
            ++mineCounts[reveal][next];
        });
    }
    int score = 0;
    for (int reveal = 0; reveal < 9; ++reveal) {
        const int groupSize = groupSizes[reveal];
        int bestMine = groupSize;
        int secondMine = groupSize;
        for (int next = 0; next < session.layouts.candidateCount(); ++next) {
            if (!remaining.test(next))
                continue;
            const int mines = mineCounts[reveal][next];
            if (mines < bestMine) {
                secondMine = bestMine;
                bestMine = mines;
            } else if (mines < secondMine)
                secondMine = mines;
        }
        score += 4 * (groupSize - bestMine) + (groupSize - secondMine);
    }
    return score;
}

template <typename Mask> vector<int> &BruteForceMultimask::Kernel<Mask>::orderCandidates(const MaskPosition &session, const int *configs, int start, int count, int depth, Workspace::Worker &worker) {
    Workspace::Layer &layer = worker.scratch.layer(depth);
    vector<int> &deaths = layer.deaths;
    deaths.resize(session.layouts.candidateCount());
    std::fill(deaths.data, deaths.data + deaths.size, 0);
    const int wordCount = Mask::kBitCount / 8;
    const Grid<unsigned long long>::FixedView<Mask::kBitCount / 8> mineWords(session.layout.mineByteWordsByConfig);
    unsigned long long sums[Mask::kBitCount / 8];
    for (int begin = 0; begin < count; begin += std::numeric_limits<unsigned char>::max()) {
        std::fill(sums, sums + Mask::kBitCount / 8, 0);
        const int end = std::min(begin + std::numeric_limits<unsigned char>::max(), count);
        for (int i = begin; i < end; ++i) {
            const unsigned long long *row = mineWords[configs[start + i]];
            for (int word = 0; word < wordCount; ++word)
                sums[word] += row[word];
        }
        for (int word = 0; word < wordCount; ++word) {
            unsigned long long value = sums[word];
            const int endCandidate = std::min(word * 8 + 8, session.layouts.candidateCount());
            for (int candidate = word * 8; candidate < endCandidate; ++candidate) {
                deaths.data[candidate] += (int)(value & std::numeric_limits<unsigned char>::max());
                value >>= 8;
            }
        }
    }
    vector<int> &order = layer.order;
    order.resize(0);
    session.unopenedCandidates.forEachSetBit([&](int candidate) {
        order.push_back(candidate);
    });
    std::sort(order.data, order.data + order.size, [&](int left, int right) {
        if (deaths.data[left] != deaths.data[right])
            return deaths.data[left] < deaths.data[right];
        return left < right;
    });
    if (count >= javaLiteConfigThreshold && order.size > 1) {
        int tieEnd = 1;
        while (tieEnd < (int)order.size && deaths.data[order.data[tieEnd]] == deaths.data[order.data[0]])
            ++tieEnd;
        if (tieEnd > 1) {
            int javaLiteScores[Mask::kBitCount];
            std::fill(javaLiteScores, javaLiteScores + Mask::kBitCount, 0);
            for (int i = 0; i < (int)tieEnd; ++i)
                javaLiteScores[order.data[i]] = javaLiteScore(session, configs, start, count, order.data[i], worker);
            std::sort(order.data, order.data + tieEnd, [&](int left, int right) {
                if (javaLiteScores[left] != javaLiteScores[right])
                    return javaLiteScores[left] > javaLiteScores[right];
                return left < right;
            });
        }
    }
    return order;
}

template <typename Mask> void BruteForceMultimask::Kernel<Mask>::writeFirstSafeMove(const MaskPosition &session, int config, BruteForceType::Result &result) {
    const Grid<unsigned char>::FixedView<Mask::kBitCount> revealByConfig(session.layout.revealByConfig);
    for (int candidate = 0; candidate < session.layouts.candidateCount(); ++candidate)
        if (revealByConfig[config][candidate] != 9) {
            result.moves.data[0].cell = session.layouts.candidates.data[candidate].cell;
            return;
        }
}

template <typename Mask> template <bool Small> void BruteForceMultimask::Kernel<Mask>::groupSafeConfigs(const MaskPosition &session, const int *configs, int start, int count, const Mask &safeMask, Workspace::Layer &layer, Workspace::Worker &worker) {
    const Grid<unsigned char>::FixedView<Mask::kBitCount> revealByConfig(session.layout.revealByConfig);
    vectorPool<int> &pool = layer.safeGroupConfigs;
    vector<Workspace::SafeGroup> &groupList = layer.safeGroupList;
    pool.data.resize(0);
    groupList.resize(0);
    int safeCandidates[Small ? 3 : Mask::kBitCount];
    int safeCount = 0;
    safeMask.forEachSetBit([&](int candidate) {
        safeCandidates[safeCount++] = candidate;
    });
    if constexpr (Small) {
        int *counts = worker.scratch.smallGroupCounts;
        vector<int> &keys = worker.scratch.smallGroupKeys;
        vector<int> &configKeys = worker.scratch.smallGroupConfigKeys;
        keys.resize(0);
        configKeys.resize(count);
        for (int i = 0; i < count; ++i) {
            const unsigned char *row = revealByConfig[configs[start + i]];
            int key = 0;
            int factor = 1;
            for (int j = 0; j < safeCount; ++j) {
                key += row[safeCandidates[j]] * factor;
                factor *= 9;
            }
            configKeys.data[i] = key;
            if (counts[key]++ == 0)
                keys.push_back(key);
        }
        for (int i = 0; i < (int)keys.size; ++i) {
            const int key = keys.data[i];
            vectorPool<int>::vector slice = pool.push_back();
            for (int j = 0; j < counts[key]; ++j)
                pool.push_back(slice, 0);
            groupList.push_back(slice);
            counts[key] = (int)slice.offset;
        }
        for (int i = 0; i < count; ++i)
            pool.data.data[counts[configKeys.data[i]]++] = configs[start + i];
        for (int i = 0; i < (int)keys.size; ++i)
            counts[keys.data[i]] = 0;
    } else {
        FlatHashTable<U128, int, U128Hash> &groupTable = worker.scratch.safeGroupTable;
        vector<int> &groupIds = layer.safeGroupIds;
        vector<int> &groupSizes = layer.safeGroupSizes;
        groupTable.clear();
        groupTable.reserve(count);
        groupIds.resize(count);
        groupSizes.resize(0);
        for (int i = 0; i < count; ++i) {
            const unsigned char *row = revealByConfig[configs[start + i]];
            U128 key;
            if (safeCount <= 16) {
                unsigned long long packed = 0;
                for (int j = 0; j < safeCount; ++j)
                    packed |= (unsigned long long)row[safeCandidates[j]] << (4 * j);
                key = U128{packed, splitmix64(packed)};
            } else {
                U128Hasher hasher;
                for (int j = 0; j < safeCount; j += 16) {
                    unsigned long long chunk = 0;
                    for (int k = 0; k < 16 && j + k < safeCount; ++k)
                        chunk |= (unsigned long long)row[safeCandidates[j + k]] << (4 * k);
                    hasher.mix(chunk);
                }
                key = hasher.finalize();
            }
            int &slot = groupTable[key];
            if (slot == 0) {
                slot = (int)groupSizes.size + 1;
                groupSizes.push_back(0);
            }
            groupIds.data[i] = slot - 1;
            ++groupSizes.data[groupIds.data[i]];
        }
        for (int i = 0; i < (int)groupSizes.size; ++i) {
            vectorPool<int>::vector slice = pool.push_back();
            for (int j = 0; j < groupSizes.data[i]; ++j)
                pool.push_back(slice, 0);
            groupList.push_back(slice);
            groupSizes.data[i] = (int)slice.offset;
        }
        for (int i = 0; i < count; ++i)
            pool.data.data[groupSizes.data[groupIds.data[i]]++] = configs[start + i];
    }
}

template <typename Mask> template <bool All, bool IsRoot> int BruteForceMultimask::Kernel<Mask>::solve(MaskPosition &session, const int *configs, int start, int count, int need, int depth, Workspace::Worker &worker, BruteForceType::Result &result) {
    const Grid<unsigned char>::FixedView<Mask::kBitCount> revealByConfig(session.layout.revealByConfig);
    ++session.nodes;
    if constexpr (All && IsRoot) {
        if (need > count)
            return -count;
        Workspace::Layer &layer = worker.scratch.layer(depth);
        result.moves.resize(session.layouts.candidateCount());
        vector<int> &order = orderCandidates(session, configs, start, count, depth, worker);
        int best = 0;
        for (int i = 0; i < (int)order.size; ++i) {
            const int candidate = order.data[i];
            for (int reveal = 0; reveal < 9; ++reveal)
                layer.groups[reveal].resize(0);
            groupByReveal(session, configs, start, count, candidate, layer.groups);
            session.unopenedCandidates.reset(candidate);
            int wins = 0;
            for (int reveal = 0; reveal < 9; ++reveal)
                if (layer.groups[reveal].size != 0) {
                    const int value = solve<false, false>(session, layer.groups[reveal].data, 0, (int)layer.groups[reveal].size, 1, depth + 1, worker, result);
                    if (value > 0)
                        wins += value;
                }
            session.unopenedCandidates.set(candidate);
            result.moves.data[candidate] = BruteForceType::Result::Move(session.layouts.candidates.data[candidate].cell, wins);
            best = std::max(best, wins);
        }
        return best;
    } else {
        if (count <= 1) {
            if (need > count)
                return -count;
            if constexpr (IsRoot)
                if (count == 1)
                    writeFirstSafeMove(session, configs[start], result);
            return count;
        }
        if (need > count)
            return -count;
        if constexpr (!IsRoot)
            if (count == 2) {
                Mask safe = session.unopenedCandidates;
                safe &= ~session.layout.mineMaskByConfig.data[configs[start]];
                safe &= ~session.layout.mineMaskByConfig.data[configs[start + 1]];
                while (safe.any()) {
                    const int candidate = safe.firstSetBit();
                    if (revealByConfig[configs[start]][candidate] != revealByConfig[configs[start + 1]][candidate])
                        return 2;
                    safe.reset(candidate);
                }
                return need <= 1 ? 1 : -1;
            }
        const bool shared = worker.sharedCache != nullptr && count >= sharedConfigThreshold;
        const U128 key = session.layouts.key({configs + start, count});
        int cached = 0;
        if (shared)
            cached = worker.sharedCache->find(key);
        else if (const int *value = worker.scratch.cache.values.find(key))
            cached = *value;
        if (cached != 0) {
            if (cached >= 0)
                return cached >= need ? cached : -cached;
            if (-cached < need)
                return cached;
        }

        Workspace::Layer &layer = worker.scratch.layer(depth);
        Mask safeMask = session.unopenedCandidates;
        for (int i = start; i < start + count; ++i) {
            safeMask &= ~session.layout.mineMaskByConfig.data[configs[i]];
            if (!safeMask.any())
                break;
        }
        if (safeMask.any()) {
            if constexpr (IsRoot && !All)
                result.moves.data[0].cell = session.layouts.candidates.data[safeMask.firstSetBit()].cell;
            session.unopenedCandidates &= ~safeMask;
            if (safeMask.popcount() <= 3)
                groupSafeConfigs<true>(session, configs, start, count, safeMask, layer, worker);
            else
                groupSafeConfigs<false>(session, configs, start, count, safeMask, layer, worker);
            std::sort(layer.safeGroupList.data, layer.safeGroupList.data + layer.safeGroupList.size, [](const Workspace::SafeGroup &left, const Workspace::SafeGroup &right) {
                if (left.count != right.count)
                    return left.count > right.count;
                return left.offset < right.offset;
            });
            int wins = 0;
            int remaining = count;
            bool reached = true;
            int upper = 0;
            for (int i = 0; i < (int)layer.safeGroupList.size; ++i) {
                const Workspace::SafeGroup &group = layer.safeGroupList.data[i];
                const int size = (int)group.count;
                remaining -= size;
                if (wins + size + remaining < need) {
                    upper = wins + size + remaining;
                    reached = false;
                    break;
                }
                const int value = solve<false, false>(session, layer.safeGroupConfigs.data.data + group.offset, 0, size, std::max(1, need - wins - remaining), depth + 1, worker, result);
                if (value <= 0) {
                    upper = wins - value + remaining;
                    reached = false;
                    break;
                }
                wins += value;
            }
            session.unopenedCandidates |= safeMask;
            if (!reached) {
                if (shared) {
                    if (upper > 0 && upper < count)
                        worker.sharedCache->store(key, -upper);
                } else
                    worker.scratch.cache.tightenUpper(key, upper, count);
                return -upper;
            }
            if (shared)
                worker.sharedCache->store(key, wins);
            else
                worker.scratch.cache.values[key] = wins;
            return wins;
        }

        vector<int> &order = orderCandidates(session, configs, start, count, depth, worker);
        vector<int> &deaths = layer.deaths;
        int best = 0;
        int upper = 0;
        for (int i = 0; i < (int)order.size; ++i) {
            const int candidate = order.data[i];
            const int target = std::max(best + 1, need);
            if (count - deaths.data[candidate] < target) {
                upper = std::max(upper, count - deaths.data[candidate]);
                break;
            }
            int reveals = 0;
            for (int j = start; j < start + count; ++j) {
                const int reveal = revealByConfig[configs[j]][candidate];
                if (reveal != 9)
                    reveals |= 1 << reveal;
                if (reveals & (reveals - 1))
                    break;
            }
            if ((reveals & (reveals - 1)) == 0)
                continue;
            for (int reveal = 0; reveal < 9; ++reveal)
                layer.groups[reveal].resize(0);
            groupByReveal(session, configs, start, count, candidate, layer.groups);
            vector<Workspace::RevealGroup> &groupList = layer.groupList;
            groupList.resize(0);
            for (int reveal = 0; reveal < 9; ++reveal)
                if (layer.groups[reveal].size != 0)
                    groupList.push_back({reveal, (int)layer.groups[reveal].size});
            std::sort(groupList.data, groupList.data + groupList.size, [](const Workspace::RevealGroup &left, const Workspace::RevealGroup &right) {
                if (left.count != right.count)
                    return left.count > right.count;
                return left.reveal < right.reveal;
            });
            session.unopenedCandidates.reset(candidate);
            int wins = 0;
            int remaining = count - deaths.data[candidate];
            bool reached = true;
            int moveUpper = 0;
            for (int k = 0; k < (int)groupList.size; ++k) {
                const Workspace::RevealGroup &group = groupList.data[k];
                const int size = group.count;
                remaining -= size;
                if (wins + size + remaining < target) {
                    moveUpper = wins + size + remaining;
                    reached = false;
                    break;
                }
                const int value = solve<false, false>(session, layer.groups[group.reveal].data, 0, size, std::max(1, target - wins - remaining), depth + 1, worker, result);
                if (value <= 0) {
                    moveUpper = wins - value + remaining;
                    reached = false;
                    break;
                }
                wins += value;
            }
            session.unopenedCandidates.set(candidate);
            if (!reached)
                upper = std::max(upper, moveUpper);
            if (reached && wins > best) {
                best = wins;
                if constexpr (IsRoot)
                    result.moves.data[0].cell = session.layouts.candidates.data[candidate].cell;
            }
        }
        if (best >= need) {
            if (shared)
                worker.sharedCache->store(key, best);
            else
                worker.scratch.cache.values[key] = best;
            return best;
        }
        if (best == 0 && upper == 0) {
            if (shared)
                worker.sharedCache->store(key, 1);
            else
                worker.scratch.cache.values[key] = 1;
            if constexpr (IsRoot)
                writeFirstSafeMove(session, configs[start], result);
            return 1;
        }
        const int failUpper = std::max(best, upper);
        if (shared) {
            if (failUpper > 0 && failUpper < count)
                worker.sharedCache->store(key, -failUpper);
        } else
            worker.scratch.cache.tightenUpper(key, failUpper, count);
        return -failUpper;
    }
}

template <typename Mask> void BruteForceMultimask::Kernel<Mask>::solveWidth(const BruteForceType::Layouts &layouts, bool scoreAll,
                                                  [[maybe_unused]] int threads, BruteForceType::Result &result, [[maybe_unused]] bool allowParallel) {
#ifndef __EMSCRIPTEN__
    if (allowParallel && threads > 1 && layouts.count() >= parallelConfigThreshold) {
        solveWidthParallel(layouts, scoreAll, threads, result);
        return;
    }
#endif
    Workspace &workspace = BruteForceMultimask().getWorkspace();
    vector<Mask> &mineMaskByConfig = workspace.masks<Mask>();
    Grid<unsigned long long> &mineByteWordsByConfig = workspace.mineByteWords;
    Grid<unsigned char> &revealByConfig = workspace.reveals;
    vector<int> &configIds = workspace.configIds;
    std::deque<Workspace::Scratch> &workers = workspace.workers;
    MaskLayout layout(mineMaskByConfig, mineByteWordsByConfig, revealByConfig);
    buildLayout(layouts, layout);
    configIds.resize(layouts.count());
    for (int configIndex = 0; configIndex < layouts.count(); ++configIndex)
        configIds.data[configIndex] = configIndex;
    MaskPosition session(layouts, layout, Mask(layouts.candidateCount()));
    if (workers.empty()) workers.emplace_back();
    Workspace::Worker worker(workers[0], nullptr);
    if (scoreAll) {
        result.moves.resize(layouts.candidateCount());
        solve<true, true>(session, configIds.data, 0, layouts.count(), 1, 0, worker, result);
    } else {
        result.moves.resize(1);
        result.moves.data[0] = BruteForceType::Result::Move(-1, 0);
        const int wins = solve<false, true>(session, configIds.data, 0, layouts.count(), 1, 0, worker, result);
        if (wins < 1)
            result.moves.data[0] = BruteForceType::Result::Move(-1, 0);
        else {
            result.moves.data[0].wins = wins;
            if (result.moves.data[0].cell < 0)
                result.moves.data[0].cell = layouts.candidates.data[0].cell;
        }
    }
    result.nodes = session.nodes;
}

#ifndef __EMSCRIPTEN__
template <typename Mask> void BruteForceMultimask::Kernel<Mask>::solveWidthParallel(const BruteForceType::Layouts &layouts, bool scoreAll,
                                                          int threads, BruteForceType::Result &result) {
    Workspace &workspace = BruteForceMultimask().getWorkspace();
    vector<Mask> &mineMaskByConfig = workspace.masks<Mask>();
    Grid<unsigned long long> &mineByteWordsByConfig = workspace.mineByteWords;
    Grid<unsigned char> &revealByConfig = workspace.reveals;
    vector<int> &configIds = workspace.configIds;
    std::deque<Workspace::Scratch> &workers = workspace.workers;
    MaskLayout layout(mineMaskByConfig, mineByteWordsByConfig, revealByConfig);
    buildLayout(layouts, layout);
    configIds.resize(layouts.count());
    for (int configIndex = 0; configIndex < layouts.count(); ++configIndex)
        configIds.data[configIndex] = configIndex;
    MaskPosition rootSession(layouts, layout, Mask(layouts.candidateCount()));
    vector<int> &order = workspace.order;
    vector<int> &deaths = workspace.deaths;
    vector<int> &uppers = workspace.uppers;
    vector<long long> &nodes = workspace.nodes;
    Workspace::ParallelCache &cache = workspace.parallelCache;
    if (workers.empty()) workers.emplace_back();
    {
        Workspace::Worker root(workers[0], nullptr);
        vector<int> &rootOrder = orderCandidates(rootSession, configIds.data, 0, layouts.count(), 0, root);
        order = rootOrder;
        deaths = root.scratch.layer(0).deaths;
    }
    const int candidateCount = (int)order.size;
    if (candidateCount == 0) {
        solveWidth(layouts, scoreAll, threads, result, false);
        return;
    }
    int threadCount = std::min(threads, candidateCount);
    if (threadCount < 1)
        threadCount = 1;
    if (threadCount == 1) {
        solveWidth(layouts, scoreAll, threads, result, false);
        return;
    }
    uppers.resize(candidateCount);
    std::fill(uppers.data, uppers.data + uppers.size, 0);
    nodes.resize(threadCount);
    std::fill(nodes.data, nodes.data + nodes.size, 0);
    if ((int)workers.size() < threadCount) workers.resize(threadCount);
    result.moves.resize(scoreAll ? layouts.candidateCount() : 1);
    if (!scoreAll)
        result.moves.data[0] = BruteForceType::Result::Move(-1, 0);
    std::atomic<int> next{0};
    std::atomic<long long> best{0};
    auto work = [&](int workerIndex) {
        if (workerIndex != 0) FloatingPoint().initializeThread();
        Workspace::Worker worker(workers[workerIndex], &cache);
        MaskPosition session(layouts, layout, Mask(layouts.candidateCount()));
        Workspace::Layer &layer = worker.scratch.layer(0);
        for (;;) {
            const int index = next.fetch_add(1, std::memory_order_relaxed);
            if (index >= candidateCount)
                break;
            const int candidate = order.data[index];
            const long long previous = best.load(std::memory_order_relaxed);
            const int previousWins = (int)(previous / (candidateCount + 1));
            const int previousIndex = candidateCount - (int)(previous % (candidateCount + 1));
            const int target = scoreAll ? 1 : std::max(1, previousWins + (index > previousIndex));
            if (!scoreAll && layouts.count() - deaths.data[candidate] < target) {
                uppers.data[index] = layouts.count() - deaths.data[candidate];
                continue;
            }
            for (int reveal = 0; reveal < 9; ++reveal)
                layer.groups[reveal].resize(0);
            const int groupCount = groupByReveal(session, configIds.data, 0, layouts.count(), candidate, layer.groups);
            if (!scoreAll && groupCount <= 1)
                continue;
            vector<Workspace::RevealGroup> &groupList = layer.groupList;
            groupList.resize(0);
            for (int reveal = 0; reveal < 9; ++reveal)
                if (layer.groups[reveal].size != 0)
                    groupList.push_back({reveal, (int)layer.groups[reveal].size});
            std::sort(groupList.data, groupList.data + groupList.size, [](const Workspace::RevealGroup &left, const Workspace::RevealGroup &right) {
                if (left.count != right.count)
                    return left.count > right.count;
                return left.reveal < right.reveal;
            });
            session.unopenedCandidates.reset(candidate);
            bool reached = true;
            int wins = 0;
            int upper = 0;
            int remaining = layouts.count() - deaths.data[candidate];
            for (int k = 0; k < (int)groupList.size; ++k) {
                const Workspace::RevealGroup &group = groupList.data[k];
                const long long current = best.load(std::memory_order_relaxed);
                const int currentWins = (int)(current / (candidateCount + 1));
                const int currentIndex = candidateCount - (int)(current % (candidateCount + 1));
                const int required = scoreAll ? 1 : std::max(1, currentWins + (index > currentIndex));
                const int size = group.count;
                remaining -= size;
                upper = wins + size + remaining;
                if (upper < required) {
                    reached = false;
                    break;
                }
                const int value = solve<false, false>(session, layer.groups[group.reveal].data, 0, size, std::max(1, required - wins - remaining), 1, worker, result);
                if (value <= 0) {
                    upper = wins - value + remaining;
                    reached = false;
                    break;
                }
                wins += value;
            }
            session.unopenedCandidates.set(candidate);
            if (scoreAll)
                result.moves.data[candidate] = BruteForceType::Result::Move(layouts.candidates.data[candidate].cell, wins);
            if (!reached) {
                uppers.data[index] = upper;
                continue;
            }
            const long long value = (long long)wins * (candidateCount + 1) + candidateCount - index;
            long long old = best.load(std::memory_order_relaxed);
            while (old < value && !best.compare_exchange_weak(old, value, std::memory_order_relaxed)) {}
        }
        nodes.data[workerIndex] = session.nodes;
    };
    int launched = 1;
    try {
        for (; launched < threadCount; ++launched)
            workers[launched].thread = std::thread(work, launched);
        work(0);
    } catch (...) {
        for (int i = 1; i < launched; ++i) workers[i].thread.join();
        cache.reset();
        throw;
    }
    for (int i = 1; i < threadCount; ++i) workers[i].thread.join();
    cache.reset();
    long long totalNodes = 0;
    for (int i = 0; i < (int)nodes.size; ++i)
        totalNodes += nodes.data[i];
    result.nodes = totalNodes;
    const long long packed = best.load(std::memory_order_relaxed);
    const int wins = (int)(packed / (candidateCount + 1));
    if (!scoreAll && wins >= 1) {
        const int candidate = order.data[candidateCount - (int)(packed % (candidateCount + 1))];
        result.moves.data[0] = BruteForceType::Result::Move(layouts.candidates.data[candidate].cell, wins);
    } else if (!scoreAll) {
        int upper = 0;
        for (int i = 0; i < (int)uppers.size; ++i)
            upper = std::max(upper, uppers.data[i]);
        if (wins == 0 && upper == 0) {
            writeFirstSafeMove(rootSession, configIds.data[0], result);
            result.moves.data[0].wins = 1;
        } else
            result.moves.data[0] = BruteForceType::Result::Move(-1, 0);
    }
}

#endif

void BruteForceMultimask::Workspace::ParallelCache::reset() {
    for (int i = 0; i < 256; ++i)
        storage[i].clear();
}

int BruteForceMultimask::Workspace::ParallelCache::find(const U128 &key) {
    const int shardIndex = (int)(key.lo % 256);
    CacheShard &shard = shards[shardIndex];
    std::lock_guard<std::mutex> lock(shard.mutex);
    const int *value = storage[shardIndex].find(key);
    return value == nullptr ? 0 : *value;
}

void BruteForceMultimask::Workspace::ParallelCache::store(const U128 &key, int value) {
    const int shardIndex = (int)(key.lo % 256);
    CacheShard &shard = shards[shardIndex];
    std::lock_guard<std::mutex> lock(shard.mutex);
    int &old = storage[shardIndex][key];
    if (old == 0 || value > 0 || (old < 0 && value > old))
        old = value;
}

BruteForceMultimask::Workspace::Scratch::Scratch() {
    std::memset(javaLiteMineCounts, 0, sizeof(javaLiteMineCounts));
    std::memset(javaLiteGroupSizes, 0, sizeof(javaLiteGroupSizes));
    std::memset(smallGroupCounts, 0, sizeof(smallGroupCounts));
}

BruteForceMultimask::Workspace::Layer &BruteForceMultimask::Workspace::Scratch::layer(int depth) {
    if ((int)layers.size() <= depth)
        layers.emplace_back();
    return layers[depth];
}

void BruteForceMultimask::solve(const BruteForceType::Layouts &layouts, bool scoreAll,
                               int threads, BruteForceType::Result &result) {
    const int count = layouts.candidateCount();
    if (count <= bitMask<1>::kBitCount)
        Kernel<bitMask<1>>().solveWidth(layouts, scoreAll, threads, result, true);
    else if (count <= bitMask<2>::kBitCount)
        Kernel<bitMask<2>>().solveWidth(layouts, scoreAll, threads, result, true);
    else if (count <= bitMask<4>::kBitCount)
        Kernel<bitMask<4>>().solveWidth(layouts, scoreAll, threads, result, true);
    else
        Kernel<bitMask<8>>().solveWidth(layouts, scoreAll, threads, result, true);
    result.layouts = layouts.count();
    if (!scoreAll && result.moves[0].cell < 0) result.moves.resize(0);
}

} // 命名空间 mss::winrate
