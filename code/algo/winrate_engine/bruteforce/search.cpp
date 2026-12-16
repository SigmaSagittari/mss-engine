#include "algo/winrate_engine/bruteforce/search.h"
#include "algo/winrate_engine/bruteforce/cache.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <deque>
#include <cstring>
#include <type_traits>
#include <utility>
#ifndef __EMSCRIPTEN__
#include <thread>
#endif

#include "core/algorithm/rng.h"
#include "core/assert.h"
#include "core/compiler.h"
#include "core/datastructure/flat_hashtable.h"
#include "core/datastructure/grid.h"
#include "core/datastructure/vector_pool.h"

namespace mss::winrate {

struct BruteForce::Search::Workspace {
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
        // 多字路径在递归前记录当前未揭位，单字路径直接在栈上保存。
        vector<unsigned long long> saved;
        // 当前递归帧所有安全组的布局编号拼接；每次分组前清空，切片只在本帧内有效。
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
#ifndef __EMSCRIPTEN__
        std::thread thread;
#endif
        long long nodes;
        vector<unsigned long long> unopened;
        vector<unsigned long long> sums;
        vector<int> safeCandidates; // 分组后即失效，各层共用。
        Grid<int> javaLiteMineCounts;
        vector<long long> javaLiteScores;
        int javaLiteGroupSizes[9];
        int smallGroupCounts[9 * 9 * 9];
        vector<int> smallGroupKeys;
        vector<int> groupIds;
        vector<int> groupSizes;
    };

    // 工作线程临时区只增不减，保留各线程的分组容量。
    std::deque<Scratch> workers;
    vector<int> configIds;
};

MSS_NOINLINE BruteForce::Search::Workspace &BruteForce::Search::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

template <bool Single, bool Cancellable> struct BruteForce::Search::Kernel {
    Cancellation *task;
    // Java-lite 重排和根并行各有启用下限。
    enum : int { javaLiteConfigThreshold = 10000, parallelConfigThreshold = 4096 };

    using Word = unsigned long long;
    using Reveals = std::conditional_t<Single, Grid<unsigned char>::FixedView<64>, const Grid<unsigned char> &>;
    // 雷用 1 << 4 编码，与数字 0 至 8 的低四位分离。
    enum : unsigned char { Mine = 16 };

    struct MaskPosition {
        const Layouts &layouts;
        Workspace::Scratch &worker;
        bool stopped;
        Cache *cache;
        // 单字直接存在当前搜索中，多字借用本线程缓冲，递归期间不扩容。
        std::conditional_t<Single, Word[1], Word *> unopened;

        MaskPosition(const Layouts &layouts, Workspace::Scratch &worker)
            : layouts(layouts), worker(worker), stopped(false), cache(nullptr) {
            worker.nodes = 0;
            const int n = layouts.candidateCount();
            worker.safeCandidates.resize(n);
            if constexpr (!Single) {
                worker.unopened.resize(words());
                unopened = worker.unopened.data;
            }
            std::fill_n(unopened, words(), ~0ULL);
            if (n % 64) unopened[n / 64] = (1ULL << (n % 64)) - 1;
        }

        int words() const { return Single ? 1 : layouts.mineMasks.cols(); }
        const Word *mines(int index) const {
            if constexpr (Single) return layouts.mineMasks[0] + index;
            return layouts.mineMasks[index];
        }
        int wordIndex(int cell) const { return Single ? 0 : cell / 64; }
        void open(int cell) { unopened[wordIndex(cell)] &= ~(1ULL << (cell % 64)); }
        void restore(int cell) { unopened[wordIndex(cell)] |= 1ULL << (cell % 64); }
    };

    long long solveWidth(Layouts &layouts, const vector<int> &roots, const Config &config, vector<Result::Move> &moves);
    void buildLayout(Layouts &layouts);
    int groupByReveal(const MaskPosition &session, const int *configs, int count, int candidate, vector<int> *groups);
    long long javaLiteScore(MaskPosition &session, const int *configs, int count, int candidate);
    vector<int> &orderCandidates(MaskPosition &session, const int *configs, int count, int depth);
    void groupSafeConfigs(MaskPosition &session, const int *configs, int count, int safeCount, Workspace::Layer &layer);
    // 正值为胜线数，负值为未达到门槛时的胜线上界取负。全算时允许零胜线。
    template <typename Group, typename Target>
    int evaluateGroups(MaskPosition &session, int groupCount, int remaining, int depth, int &height, Group group, Target required);
    template <bool Ordered, typename Target>
    int evaluate(MaskPosition &session, Workspace::Layer &layer, int candidate, int remaining, int depth, int &height, Target required);
    template <typename Target> int score(MaskPosition &session, const int *configs, int count, int candidate, int safe, int depth, int &height, Target required);
    int solve(MaskPosition &session, const int *configs, int count, int need, int depth, int &parentHeight);
};

U128 BruteForce::Search::Layouts::key(span<const int> ids) const {
    const unsigned long long count = ids.size;
    U128 value{count, count};
    for (int id : ids) {
        const unsigned long long hash = hashes[id];
        value.lo += hash;
        value.hi ^= hash;
    }
    value.lo = splitmix64(value.lo);
    return value;
}

template <bool Single, bool Cancellable> void BruteForce::Search::Kernel<Single, Cancellable>::buildLayout(Layouts &layouts) {
    const int count = layouts.count();
    const int n = layouts.candidateCount();
    const int width = Single ? 64 : (n + 7) / 8 * 8;
    if (layouts.reveals.rows() != count || layouts.reveals.cols() != width)
        layouts.reveals.resize(count, width, 0);
    layouts.hashes.resize(count);
    for (int config = 0; config < count; ++config) {
        layouts.hashes[config] = splitmix64(config);
        const Word *mask = layouts.mineMasks[config];
        auto isMine = [&](int id) { return (mask[Single ? 0 : id / 64] >> (id % 64)) & 1; };
        unsigned char *reveals = layouts.reveals[config];
        for (int candidate = 0; candidate < layouts.candidateCount(); ++candidate) {
            if (isMine(candidate)) {
                reveals[candidate] = Mine;
                continue;
            }
            const Layouts::Candidate &current = layouts.candidates.data[candidate];
            int value = current.fixedMines;
            for (int i = 0; i < current.neighborCount; ++i)
                value += isMine(layouts.neighbors[current.neighborFirst + i]);
            reveals[candidate] = value;
        }
    }
}

template <bool Single, bool Cancellable> int BruteForce::Search::Kernel<Single, Cancellable>::groupByReveal(const MaskPosition &session, const int *configs, int count, int candidate, vector<int> *groups) {
    const Reveals revealByConfig(session.layouts.reveals);
    for (int i = 0; i < 9; ++i) groups[i].clear();
    int safe = 0;
    for (int i = 0; i < count; ++i) {
        const int config = configs[i];
        const int reveal = revealByConfig[config][candidate];
        if (reveal == Mine)
            continue;
        ++safe;
        groups[reveal].push_back(config);
    }
    return safe;
}

template <bool Single, bool Cancellable> long long BruteForce::Search::Kernel<Single, Cancellable>::javaLiteScore(MaskPosition &session, const int *configs, int count, int candidate) {
    Workspace::Scratch &worker = session.worker;
    const Reveals revealByConfig(session.layouts.reveals);
    Grid<int> &mineCounts = worker.javaLiteMineCounts;
    mineCounts.resize(9, session.layouts.candidateCount(), 0);
    int (&groupSizes)[9] = worker.javaLiteGroupSizes;
    std::fill(groupSizes, groupSizes + 9, 0);
    for (int i = 0; i < count; ++i) {
        const int config = configs[i];
        const int reveal = revealByConfig[config][candidate];
        if (reveal == Mine)
            continue;
        ++groupSizes[reveal];
        const Word *mines = session.mines(config);
        for (int w = 0; w < session.words(); ++w)
            for (Word bits = mines[w] & session.unopened[w]; bits; bits &= bits - 1)
                ++mineCounts[reveal][w * 64 + std::countr_zero(bits)];
    }
    long long score = 0;
    for (int reveal = 0; reveal < 9; ++reveal) {
        const int groupSize = groupSizes[reveal];
        if (!groupSize) continue;
        int bestMine = groupSize;
        int secondMine = groupSize;
        for (int next = 0; next < session.layouts.candidateCount(); ++next) {
            if (next == candidate || !(session.unopened[session.wordIndex(next)] & (1ULL << (next % 64))))
                continue;
            const int mines = mineCounts[reveal][next];
            if (mines < bestMine) {
                secondMine = bestMine;
                bestMine = mines;
            } else if (mines < secondMine)
                secondMine = mines;
        }
        score += 4LL * (groupSize - bestMine) + (groupSize - secondMine);
    }
    return score;
}

template <bool Single, bool Cancellable> vector<int> &BruteForce::Search::Kernel<Single, Cancellable>::orderCandidates(MaskPosition &session, const int *configs, int count, int depth) {
    Workspace::Scratch &worker = session.worker;
    Workspace::Layer &layer = worker.layer(depth);
    vector<int> &deaths = layer.deaths;
    deaths.resize(session.layouts.candidateCount());
    const Reveals reveals(session.layouts.reveals);
    const int wordCount = (session.layouts.candidateCount() + 7) / 8;
    Word local[8];
    Word *sums = local;
    if constexpr (!Single) {
        worker.sums.resize(wordCount);
        sums = worker.sums.data;
    }
    // 每字节独立累加，最多 255 行，避免进位污染相邻候选。
    for (int begin = 0; begin < count;) {
        std::fill(sums, sums + wordCount, 0);
        const int end = begin + std::min(255, count - begin);
        for (int i = begin; i < end; ++i) {
            const unsigned char *row = reveals[configs[i]];
            for (int word = 0; word < wordCount; ++word) {
                Word packed;
                std::memcpy(&packed, row + word * 8, sizeof(Word));
                sums[word] += (packed >> 4) & 0x0101010101010101ULL;
            }
        }
        for (int word = 0; word < wordCount; ++word) {
            Word value = sums[word];
            const int endCandidate = std::min(word * 8 + 8, session.layouts.candidateCount());
            for (int candidate = word * 8; candidate < endCandidate; ++candidate) {
                const int hits = std::endian::native == std::endian::little ? value & 255 : value >> 56;
                if (begin == 0) deaths[candidate] = hits;
                else deaths[candidate] += hits;
                if constexpr (std::endian::native == std::endian::little) value >>= 8;
                else value <<= 8;
            }
        }
        begin = end;
    }
    vector<int> &order = layer.order;
    order.clear();
    for (int w = 0; w < session.words(); ++w)
        for (Word bits = session.unopened[w]; bits; bits &= bits - 1)
            order.push_back(w * 64 + std::countr_zero(bits));
    std::sort(order.data, order.data + order.size, [&](int left, int right) {
        if (deaths.data[left] != deaths.data[right])
            return deaths.data[left] < deaths.data[right];
        return left < right;
    });
    if (count >= javaLiteConfigThreshold && order.size > 1 && deaths[order[0]] > 0) {
        int tieEnd = 1;
        while (tieEnd < (int)order.size && deaths.data[order.data[tieEnd]] == deaths.data[order.data[0]])
            ++tieEnd;
        if (tieEnd > 1) {
            vector<long long> &javaLiteScores = worker.javaLiteScores;
            javaLiteScores.resize(session.layouts.candidateCount());
            for (int i = 0; i < tieEnd; ++i)
                javaLiteScores[order.data[i]] = javaLiteScore(session, configs, count, order.data[i]);
            std::sort(order.data, order.data + tieEnd, [&](int left, int right) {
                if (javaLiteScores[left] != javaLiteScores[right])
                    return javaLiteScores[left] > javaLiteScores[right];
                return left < right;
            });
        }
    }
    return order;
}

template <bool Single, bool Cancellable> void BruteForce::Search::Kernel<Single, Cancellable>::groupSafeConfigs(MaskPosition &session, const int *configs, int count, int safeCount, Workspace::Layer &layer) {
    Workspace::Scratch &worker = session.worker;
    const Reveals revealByConfig(session.layouts.reveals);
    vectorPool<int> &pool = layer.safeGroupConfigs;
    vector<Workspace::SafeGroup> &groupList = layer.safeGroupList;
    // 危险：每个布局恰好写入一次，完成分组前不读取编号。
    pool.data.resize(count);
    groupList.clear();
    int offset = 0;
    auto addGroup = [&](int &size) {
        groupList.push_back({offset, size});
        const int startIndex = offset;
        offset += size;
        size = startIndex;
    };
    const vector<int> &safeCandidates = worker.safeCandidates;
    if (safeCount <= 3) {
        int *counts = worker.smallGroupCounts;
        vector<int> &keys = worker.smallGroupKeys;
        vector<int> &configKeys = worker.groupIds;
        // 计数开始后不再申请内存，避免扩容异常留下未清理的桶。
        const int maxGroups = std::min(count, safeCount == 1 ? 9 : safeCount == 2 ? 81 : 729);
        keys.resize(maxGroups);
        keys.clear();
        groupList.resize(maxGroups);
        groupList.clear();
        configKeys.resize(count);
        for (int i = 0; i < count; ++i) {
            const unsigned char *row = revealByConfig[configs[i]];
            int key = row[safeCandidates[0]];
            if (safeCount >= 2) key += 9 * row[safeCandidates[1]];
            if (safeCount == 3) key += 81 * row[safeCandidates[2]];
            configKeys.data[i] = key;
            if (counts[key]++ == 0)
                keys.push_back(key);
        }
        for (int i = 0; i < keys.size; ++i) addGroup(counts[keys[i]]);
        for (int i = 0; i < count; ++i)
            pool.data.data[counts[configKeys.data[i]]++] = configs[i];
        for (int i = 0; i < (int)keys.size; ++i)
            counts[keys.data[i]] = 0;
    } else {
        FlatHashTable<U128, int, U128Hash> &groupTable = worker.safeGroupTable;
        vector<int> &groupIds = worker.groupIds;
        vector<int> &groupSizes = worker.groupSizes;
        groupTable.clear();
        groupTable.reserve(count);
        groupIds.resize(count);
        groupSizes.clear();
        for (int i = 0; i < count; ++i) {
            const unsigned char *row = revealByConfig[configs[i]];
            auto pack = [&](int first, int end) {
                Word packed = 0;
                for (int j = end - 1; j >= first; --j)
                    packed = (packed << 4) | row[safeCandidates[j]];
                return packed;
            };
            U128 key;
            if (safeCount <= 16) {
                const Word packed = pack(0, safeCount);
                key = U128{packed, splitmix64(packed)};
            } else {
                U128Hasher hasher;
                for (int j = 0; j < safeCount; j += 16)
                    hasher.mix(pack(j, std::min(j + 16, safeCount)));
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
        for (int i = 0; i < groupSizes.size; ++i) addGroup(groupSizes[i]);
        for (int i = 0; i < count; ++i)
            pool.data.data[groupSizes.data[groupIds.data[i]]++] = configs[i];
    }
}

template <bool Single, bool Cancellable> template <typename Group, typename Target>
int BruteForce::Search::Kernel<Single, Cancellable>::evaluateGroups(MaskPosition &session, int groupCount, int remaining, int depth,
                                                     int &height, Group group, Target required) {
    int wins = 0;
    for (int i = 0; i < groupCount; ++i) {
        const auto [ids, size] = group(i);
        if (!size) continue;
        // 并行搜索时其他线程随时可能提高门槛。
        const int target = required();
        if (wins + remaining < target) return -(wins + remaining);
        remaining -= size;
        const int value = solve(session, ids, size, std::max(1, target - wins - remaining), depth + 1, height);
        if (value <= 0) return -(wins - value + remaining);
        wins += value;
    }
    return wins;
}

template <bool Single, bool Cancellable> template <bool Ordered, typename Target>
int BruteForce::Search::Kernel<Single, Cancellable>::evaluate(MaskPosition &session, Workspace::Layer &layer, int candidate, int remaining,
                                               int depth, int &height, Target required) {
    vector<Workspace::RevealGroup> &groups = layer.groupList;
    if constexpr (Ordered) {
        groups.clear();
        for (int reveal = 0; reveal < 9; ++reveal)
            if (layer.groups[reveal].size) groups.push_back({reveal, (int)layer.groups[reveal].size});
        std::sort(groups.data, groups.data + groups.size, [](const Workspace::RevealGroup &a, const Workspace::RevealGroup &b) {
            if (a.count != b.count) return a.count > b.count;
            return a.reveal < b.reveal;
        });
    }
    auto byReveal = [&](int i) {
        const vector<int> &group = layer.groups[Ordered ? groups[i].reveal : i];
        return std::pair{group.data, (int)group.size};
    };
    session.open(candidate);
    const int wins = evaluateGroups(session, Ordered ? (int)groups.size : 9, remaining, depth, height, byReveal, required);
    session.restore(candidate);
    return wins;
}

template <bool Single, bool Cancellable> int BruteForce::Search::Kernel<Single, Cancellable>::solve(MaskPosition &session, const int *configs, int count, int need, int depth, int &parentHeight) {
    const Reveals revealByConfig(session.layouts.reveals);
    Workspace::Scratch &worker = session.worker;
    Cache &cache = *session.cache;
    int height = 1;
    ++worker.nodes;
    if constexpr (Cancellable) {
        if (!(worker.nodes & 4095) && !task->running()) {
            session.stopped = true;
            return -count;
        }
    }
    if (need > count) return -count;
    if (count == 1) return 1;
    if (count == 2) {
        const Word *a = session.mines(configs[0]);
        const Word *b = session.mines(configs[1]);
        for (int w = 0; w < session.words(); ++w) {
            for (Word safe = session.unopened[w] & ~(a[w] | b[w]); safe; safe &= safe - 1) {
                const int candidate = w * 64 + std::countr_zero(safe);
                if (revealByConfig[configs[0]][candidate] != revealByConfig[configs[1]][candidate])
                    return 2;
            }
        }
        return need == 1 ? 1 : -1;
    }
    const U128 key = session.layouts.key({configs, count});
    const int cached = cache.find(key);
    if (cached != 0) {
        if (cached >= 0)
            return cached >= need ? cached : -cached;
        if (-cached < need)
            return cached;
    }

    Workspace::Layer &layer = worker.layer(depth);
    const int words = session.words();
    Word single;
    Word *saved = &single;
    if constexpr (!Single) {
        layer.saved.resize(words);
        saved = layer.saved.data;
    }
    vector<int> &safeCandidates = worker.safeCandidates;
    int safeCount = 0;
    for (int w = 0; w < words; ++w) {
        saved[w] = session.unopened[w];
        Word safe = saved[w];
        for (int i = 0; safe && i < count; ++i)
            safe &= ~session.mines(configs[i])[w];
        session.unopened[w] ^= safe;
        for (; safe; safe &= safe - 1)
            safeCandidates[safeCount++] = w * 64 + std::countr_zero(safe);
    }
    if (safeCount) {
        groupSafeConfigs(session, configs, count, safeCount, layer);
        // 全部必安格的数字都相同时，布局集合与缓存键不变，直接在本层继续猜测。
        if (layer.safeGroupList.size > 1) {
            std::sort(layer.safeGroupList.data, layer.safeGroupList.data + layer.safeGroupList.size, [](const Workspace::SafeGroup &left, const Workspace::SafeGroup &right) {
                if (left.count != right.count)
                    return left.count > right.count;
                return left.offset < right.offset;
            });
            auto bySafeCells = [&](int i) {
                const Workspace::SafeGroup &group = layer.safeGroupList[i];
                return std::pair{layer.safeGroupConfigs.data.data + group.offset, (int)group.count};
            };
            const int wins = evaluateGroups(session, layer.safeGroupList.size, count, depth, height, bySafeCells, [need] { return need; });
            std::copy_n(saved, words, session.unopened);
            parentHeight = std::max(parentHeight, height + 1);
            if constexpr (Cancellable)
                if (session.stopped) return -count;
            if (wins > -count && wins != 0) cache.store(key, wins, height);
            return wins;
        }
    }

    vector<int> &order = orderCandidates(session, configs, count, depth);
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
        const int wins = score(session, configs, count, candidate, count - deaths[candidate], depth, height, [target] { return target; });
        if (wins < 0) {
            if constexpr (Cancellable)
                if (session.stopped) {
                    std::copy_n(saved, words, session.unopened);
                    return -count;
                }
            upper = std::max(upper, -wins);
        } else if (wins > best) best = wins;
    }
    parentHeight = std::max(parentHeight, height + 1);
    if (safeCount) std::copy_n(saved, words, session.unopened);
    if (best >= need) {
        cache.store(key, best, height);
        return best;
    }
    if (best == 0 && upper == 0) {
        cache.store(key, 1, height);
        return need == 1 ? 1 : -1;
    }
    const int failUpper = std::max(best, upper);
    if (failUpper > 0 && failUpper < count) cache.store(key, -failUpper, height);
    return -failUpper;
}

// 只能揭出一种数字的猜测可推迟到最后。若所有候选均如此，只能赢一个布局。
template <bool Single, bool Cancellable> template <typename Target>
int BruteForce::Search::Kernel<Single, Cancellable>::score(MaskPosition &session, const int *configs, int count, int candidate, int safe,
                                            int depth, int &height, Target required) {
    const Reveals reveals(session.layouts.reveals);
    int first = Mine;
    for (int i = 0; i < count; ++i) {
        const int value = reveals[configs[i]][candidate];
        if (value == Mine) continue;
        if (first == Mine) first = value;
        else if (first != value) {
            Workspace::Layer &layer = session.worker.layer(depth);
            groupByReveal(session, configs, count, candidate, layer.groups);
            return evaluate<true>(session, layer, candidate, safe, depth, height, required);
        }
    }
    return 0;
}

template <bool Single, bool Cancellable> long long BruteForce::Search::Kernel<Single, Cancellable>::solveWidth(Layouts &layouts, const vector<int> &roots,
        const Config &config, vector<Result::Move> &moves) {
    buildLayout(layouts);
    const int count = layouts.count();
    auto &[workers, ids] = Search().getWorkspace();
    ids.resize(count);
    for (int i = 0; i < count; ++i) ids[i] = i;
    int threads = 1;
#ifndef __EMSCRIPTEN__
    if (config.threads > 1 && count >= parallelConfigThreshold)
        threads = std::min(config.threads, roots.size ? (int)roots.size : layouts.candidateCount());
#endif
    if ((int)workers.size() < threads) workers.resize(threads);
    MaskPosition root(layouts, workers[0]);
    Workspace::Layer &first = root.worker.layer(0);
    const vector<int> &order = roots.size ? roots : orderCandidates(root, ids.data, count, 0);
    const vector<int> &deaths = first.deaths;
    // 必安首招可先走且不损失胜线。无论线程数，均选择格号最小的必安格。
    const bool compare = !roots.size && deaths[order[0]] != 0;
    const int tasks = compare || roots.size ? (int)order.size : 1;
    threads = std::min(threads, tasks);
    Cache cache(config.cacheMemoryLimit, threads);
    root.cache = &cache;
    const long long stride = tasks + 1LL;
    std::atomic<long long> next{0};
    // 胜线数优先，平分时按尝试顺序。单线程和并行共用相同的剪枝和比较。
    std::atomic<long long> optimum{0};
    auto work = [&](MaskPosition &session) {
        Workspace::Layer &layer = session.worker.layer(0);
        int height = 0;
        for (;;) {
            const long long index = next.fetch_add(1, std::memory_order_relaxed);
            if (index >= tasks) break;
            if constexpr (Cancellable)
                if (!task->running()) break;
            const int candidate = order[index];
            if (!compare) {
                const int safe = groupByReveal(session, ids.data, count, candidate, layer.groups);
                const int wins = evaluate<false>(session, layer, candidate, safe, 0, height, [] { return 1; });
                moves[index] = {layouts.candidates[candidate].cell, wins};
                continue;
            }
            auto required = [&] {
                const long long current = optimum.load(std::memory_order_relaxed);
                return std::max(1, (int)(current / stride) + (index > tasks - current % stride));
            };
            const int safe = count - deaths[candidate];
            if (safe < required()) break;
            const int wins = score(session, ids.data, count, candidate, safe, 0, height, required);
            if (wins <= 0) continue;
            const long long value = wins * stride + tasks - index;
            long long old = optimum.load(std::memory_order_relaxed);
            while (old < value && !optimum.compare_exchange_weak(old, value, std::memory_order_relaxed)) {}
        }
    };
#ifndef __EMSCRIPTEN__
    std::atomic<bool> failed{false};
    auto run = [&](Workspace::Scratch &worker) {
        try {
            FloatingPoint().initializeThread();
            MaskPosition session(layouts, worker);
            session.cache = &cache;
            work(session);
        } catch (...) {
            failed.store(true, std::memory_order_relaxed);
            next.store(tasks, std::memory_order_relaxed);
        }
    };
    int launched = 1;
    try {
        for (; launched < threads; ++launched)
            workers[launched].thread = std::thread(run, std::ref(workers[launched]));
        work(root);
    } catch (...) {
        failed.store(true, std::memory_order_relaxed);
        next.store(tasks, std::memory_order_relaxed);
    }
    for (int i = 1; i < launched; ++i) workers[i].thread.join();
    assert_(!failed.load(std::memory_order_relaxed), "暴力搜索线程启动或执行失败");
#else
    work(root);
#endif
    if (compare) {
        const long long value = optimum.load(std::memory_order_relaxed);
        if (value) {
            const int candidate = order[tasks - value % stride];
            moves[0] = {layouts.candidates[candidate].cell, (int)(value / stride)};
        } else {
            int candidate = 0;
            while (layouts.reveals[0][candidate] == Mine) ++candidate;
            moves[0] = {layouts.candidates[candidate].cell, 1};
        }
    }
    long long nodes = 1;
    for (int i = 0; i < threads; ++i) nodes += workers[i].nodes;
    return nodes;
}

BruteForce::Search::Workspace::Scratch::Scratch() : nodes(0) {
    std::memset(smallGroupCounts, 0, sizeof(smallGroupCounts));
}

BruteForce::Search::Workspace::Layer &BruteForce::Search::Workspace::Scratch::layer(int depth) {
    while ((int)layers.size() <= depth)
        layers.emplace_back();
    return layers[depth];
}

long long BruteForce::Search::solve(Layouts &layouts, const vector<int> &roots, const Config &config, vector<Result::Move> &moves) {
    const int count = layouts.candidateCount();
    moves.resize(roots.size ? roots.size : 1);
    return Cancellation::Check().dispatch([&]<bool Cancellable>(Cancellation *task) {
        if (count <= 64) return Kernel<true, Cancellable>{task}.solveWidth(layouts, roots, config, moves);
        return Kernel<false, Cancellable>{task}.solveWidth(layouts, roots, config, moves);
    });
}

} // 命名空间 mss::winrate
