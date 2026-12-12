#include "algo/thrp_engine/dom/dom.h"

#include <algorithm>
#include <bit>
#include <compare>
#include <cstring>
#include <limits>

#include "core/assert.h"
#include "core/compiler.h"
#include "core/datastructure/bit_mask.h"
#include "core/datastructure/flat_hashtable.h"
#include "core/datastructure/span.h"
#include "core/datastructure/vector.h"
#include "core/datastructure/vector_pool.h"

namespace mss::thrp::dom {

// 保存 DOM 前沿求解所用的候选双击及其覆盖关系。
struct ClickGraph {
    struct Scopes {
        int size() const { return (int)ends.size; }
        // 借用已追加区间，扩容、清空或销毁后失效。
        span<const int> operator[](int index) const;
        void clear() { ends.size = values.size = 0; }
        // 复制一个区间，扩容时旧视图失效。
        void append(span<const int> items);
        // 覆写区间并去掉映射为负的候选。source 与本对象不重叠，order 列出互异原区间号，空时保留原顺序。
        void remap(const Scopes &source, const vector<int> &inverse, span<const int> order = {});
        // ranks 按原候选列出扫描名次，负值表示移除。delta 以扫描名次为下标累加起止事件。
        void intervals(const vector<int> &ranks, vector<int> &delta) const;

      private:
        vector<int> values, ends;
    };

    vector<int> candidates; // 双击候选下标到盘面格号的映射，各段元素均为候选下标。
    Scopes neighbors; // 第 i 段为候选 i 的相邻候选，可通过连续双击传播。
    Scopes zeroScopes; // 每段为一个待开零区可触达的候选，已付种子存在时放在最后一段。
    Scopes mineScopes; // 按雷格号升序，每段是需要这面旗的候选，已插旗时该段为空。
    Scopes singleScopes; // 按格号升序，每段为一个未被零区覆盖的数字格可用的双击中心。
    bool prepaidSeed; // 已揭双击中心合为一个零区种子，前沿初值计入这一击，结算时扣除。

    ClickGraph() : prepaidSeed(false) {}
    // 清空各段并保留容量，旧视图失效。
    void clear();
    // order 以新下标列出保留的原候选，inverse 写回原候选到新下标的映射，移除项为负值。source 与本图不重叠。
    void remap(const ClickGraph &source, span<const int> order, vector<int> &inverse);
    // 基本点击单位数，依次为零区、已付种子（若有）、独立数字格。
    int baseClicks() const { return zeroScopes.size() + singleScopes.size(); }
    // index 使用上述顺序。返回原区间的借用视图，有效期见 Scopes。
    span<const int> baseScope(int index) const;
};

inline span<const int> ClickGraph::Scopes::operator[](int index) const {
    const int begin = index ? ends[index - 1] : 0, count = ends[index] - begin;
    return {count ? values.data + begin : nullptr, count};
}

inline span<const int> ClickGraph::baseScope(int index) const {
    const int openings = zeroScopes.size();
    return index < openings ? zeroScopes[index] : singleScopes[index - openings];
}

void ClickGraph::Scopes::append(span<const int> items) {
    const int begin = values.size;
    values.resize(begin + items.size);
    if (items.size) std::memcpy(values.data + begin, items.data, items.size * sizeof(int));
    ends.push_back(values.size);
}

void ClickGraph::Scopes::remap(const Scopes &source, const vector<int> &inverse, span<const int> order) {
    values.resize(source.values.size);
    ends.resize(order.size ? order.size : source.size());
    int used = 0;
    for (int row = 0; row < size(); ++row) {
        const int begin = used;
        for (int id : source[order.size ? order[row] : row])
            if (inverse[id] >= 0) values[used++] = inverse[id];
        if (used > begin + 1) std::sort(values.data + begin, values.data + used);
        ends[row] = used;
    }
    values.size = used;
}

void ClickGraph::Scopes::intervals(const vector<int> &ranks, vector<int> &delta) const {
    for (int i = 0; i < size(); ++i) {
        int first = std::numeric_limits<int>::max(), last = -1;
        for (int center : (*this)[i]) {
            const int rank = ranks[center];
            if (rank < 0) continue;
            first = std::min(first, rank);
            last = std::max(last, rank);
        }
        if (first >= last) continue;
        ++delta[first];
        --delta[last];
    }
}

void ClickGraph::remap(const ClickGraph &source, span<const int> order, vector<int> &inverse) {
    prepaidSeed = source.prepaidSeed;
    inverse.resize(source.candidates.size);
    std::fill_n(inverse.data, inverse.size, -1);
    candidates.resize(order.size);
    for (int id = 0; id < order.size; ++id) {
        inverse[order[id]] = id;
        candidates[id] = source.candidates[order[id]];
    }
    if (order.size) neighbors.remap(source.neighbors, inverse, order);
    else neighbors.clear();
    zeroScopes.remap(source.zeroScopes, inverse);
    mineScopes.remap(source.mineScopes, inverse);
    singleScopes.remap(source.singleScopes, inverse);
}

void ClickGraph::clear() {
    candidates.size = 0;
    for (Scopes *scopes : {&neighbors, &zeroScopes, &mineScopes, &singleScopes}) scopes->clear();
    prepaidSeed = false;
}

// 在点击图的前沿上求覆盖剩余安全格的最小点击数。
struct FrontierSolver {
    // model 至少有一个候选，各段按扫掠后的候选下标升序排列，同一前沿最多 64 个活跃因子。
    // budget 是扣除拔错旗费用后的非负余击。恰好用完也算求得，已付种子不再计费。
    ThrPDom::Result minimum(const ClickGraph &model, int budget, const int *singleCells);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    struct Schedule;
    struct RemainingClickBound;
    struct Step;
    struct Dominance;
    int prepare(const ClickGraph &model, Schedule &schedule, const int *singleCells);
};

struct FrontierSolver::Schedule {
    enum { signatureCapacity = (Board::maxCells + 63) / 64 };

    struct FactorLayer {
        unsigned long long flagMember, baseMember, activeAfter, baseAfter, ownBase;
        int futureCredits;
    };

    struct Contacts {
        struct Opening { unsigned long long words[signatureCapacity]; int next; };
        int firstContact[Board::maxCells], contactOrder[Board::maxCells], slot[Board::maxCells], slotLast[Board::maxCells];
        unsigned long long compactFuture[Board::maxCells][signatureCapacity];
        Opening openings[Board::maxCells];
        int firstOpening[Board::maxCells], openingCount[Board::maxCells];
    };

    FactorLayer layers[Board::maxCells];
    Contacts contacts;
};

struct FrontierSolver::Workspace {
    // 借用连通池内存，扩容或清空后失效。
    using Signature = span<const unsigned long long>;

    // 前沿两张表都只把条目编号放进探测表，完整键存于各自的连续条目数组。
    struct FrontierIndex {
        static constexpr mss::size_t vacant = -1;
        vector<mss::size_t> slots; // 容量为 2 的幂。locate 返回匹配槽或空槽的下标。

        void reset(mss::size_t count) {
            slots.resize(count);
            std::fill_n(slots.data, count, vacant);
        }

        template <typename Matches> mss::size_t locate(unsigned long long hash, const Matches &matches) const {
            const mss::size_t mask = slots.size - 1;
            mss::size_t at = hash & mask;
            while (slots[at] != vacant && !matches(slots[at])) at = (at + 1) & mask;
            return at;
        }
    };

    // 每层去重连通签名。空签名为 0。reset 之后旧编号和借用视图均失效。
    struct ConnectivityPool {
        struct Entry {
            mss::size_t offset;
            int length;
            unsigned long long hash;
        };

        FrontierIndex index;
        vector<Entry> entries;
        vector<unsigned long long> words;

        Signature operator[](mss::size_t id) const {
            const Entry &entry = entries[id];
            return {words.data + entry.offset, entry.length};
        }

        void rehash(mss::size_t capacity) {
            index.reset(capacity);
            for (mss::size_t id = 0; id < (mss::size_t)entries.size; ++id)
                index.slots[index.locate(entries[id].hash, [](mss::size_t) { return false; })] = id;
        }

        void reset(mss::size_t expected) {
            entries.resize(expected);
            entries.size = 0;
            words.resize(1);
            words[0] = 0;
            // 空签名始终为 0，空区间仍有有效起点。
            entries.push_back({0, 0, 0});
            const decltype(index.slots.size) slots = std::max<mss::size_t>(16, expected * 2);
            rehash(std::bit_ceil(slots));
        }

        mss::size_t internWord(Signature components) {
            if (!components.size) return 0;
            return intern<true>(components);
        }

        template <bool unordered = false>
        mss::size_t intern(Signature signature) {
            unsigned long long hash = signature.size;
            for (unsigned long long word : signature) {
                if constexpr (unordered) hash += splitmix64(word);
                else hash = splitmix64(hash ^ word);
            }
            mss::size_t slot = index.locate(hash, [&](mss::size_t id) {
                const Entry &entry = entries[id];
                if (entry.hash != hash || entry.length != signature.size) return false;
                const unsigned long long *other = words.data + entry.offset;
                if (std::equal(signature.begin(), signature.end(), other)) return true;
                if constexpr (!unordered) return false;

                // 单字分量可按生成顺序存储。查重时每个分量只能匹配一次，重复项也计入。
                if (signature.size > 64) return std::is_permutation(signature.begin(), signature.end(), other);
                unsigned long long matched = 0;
                for (unsigned long long word : signature) {
                    int i = 0;
                    while (i < signature.size && ((matched & (1ULL << i)) || other[i] != word)) ++i;
                    if (i == signature.size) return false;
                    matched |= 1ULL << i;
                }
                return true;
            });
            if (index.slots[slot] != FrontierIndex::vacant) return index.slots[slot];
            if (entries.size == index.slots.size / 2) {
                rehash(index.slots.size * 2);
                slot = index.locate(hash, [](mss::size_t) { return false; });
            }
            const mss::size_t id = entries.size;
            const mss::size_t offset = words.size;
            words.resize(words.size + signature.size);
            std::copy_n(signature.data, signature.size, words.data + offset);
            entries.push_back({offset, signature.size, hash});
            index.slots[slot] = id;
            return id;
        }

    };

    using ProjectionBuffer = unsigned long long[Schedule::signatureCapacity * Board::maxCells];

    struct ComponentProjection {
        ProjectionBuffer &buffer;
        int size, closed; // 已存的机器字数，以及不再接触前沿的分量数。
    };

    // 按当前中心的取舍推进连通签名。分量按等长字序列存放，slot 为负表示当前中心无前沿位。
    template <int FixedWords> struct ContactProjection {
        int words, word;
        unsigned long long bit;
        unsigned long long merged[Board::maxCells / 64];
        ComponentProjection skip, take;
        ContactProjection(int width, int slot, Signature future, ProjectionBuffer &skipped, ProjectionBuffer &selected)
            : words(FixedWords ? FixedWords : width), word(slot < 0 ? 0 : slot / 64),
              bit(slot < 0 ? 0 : 1ULL << (slot % 64)), skip{skipped, 0, 0}, take{selected, 0, 0} {
            std::copy_n(future.begin(), words, merged);
        }

        // 两个输出缓冲在当前末尾均须至少留一个分量的空间。
        void add(Signature component) {
            const bool joins = (component[word] & bit) != 0;
            unsigned long long occupied = 0;
            for (int i = 0; i < words; ++i) {
                const unsigned long long remaining = component[i] & ~(i == word ? bit : 0);
                occupied |= remaining;
                skip.buffer[skip.size + i] = remaining;
                if (joins) merged[i] |= remaining;
                else take.buffer[take.size + i] = remaining;
            }
            if (occupied) skip.size += words;
            else ++skip.closed;
            if (!joins) {
                if (occupied) take.size += words;
                else ++take.closed;
            }
        }

        void finish() {
            unsigned long long occupied = 0;
            for (int i = 0; i < words; ++i) occupied |= merged[i];
            if (!occupied) ++take.closed;
            else {
                std::copy_n(merged, words, take.buffer + take.size);
                take.size += words;
            }
        }
    };

    struct FactorTable {
        struct Entry {
            unsigned long long hits;
            mss::size_t connectivityId;
            int cost;
            bool alive;
        };

        vector<Entry> entries;
        FrontierIndex index;
        mss::size_t live;

        FactorTable() : live(0) {}

        // 每个入层状态最多生成两个后继，按上限一次建表。
        void reset(mss::size_t expected) {
            entries.size = live = 0;
            entries.resize(expected);
            entries.size = 0;
            const decltype(index.slots.size) slots = expected + (expected + 2) / 3;
            index.reset(std::bit_ceil(slots));
        }

        void add(mss::size_t id, unsigned long long hits, unsigned long long hash, int cost) {
            const mss::size_t slot = index.locate(hash, [&](mss::size_t at) {
                return entries[at].connectivityId == id && entries[at].hits == hits;
            });
            if (index.slots[slot] != FrontierIndex::vacant) {
                Entry &entry = entries[index.slots[slot]];
                entry.cost = std::min(entry.cost, cost);
                return;
            }
            index.slots[slot] = entries.size;
            entries.push_back({hits, id, cost, true});
            ++live;
        }

        // 支配剪枝在插入结束后执行，下一层才重建索引。
        void erase(Entry &entry) {
            entry.alive = false;
            --live;
        }

    };

    Schedule schedule;
    struct Connection {
        struct Transition {
            mss::size_t connectivityId;
            int closed;
            unsigned long long hashSeed;
        };

        Transition branch[2];
        int penalty[2];
        bool ready;
    };

    struct Factors {
        struct Factor { int index, first, last; bool flag; };
        Factor ranges[Board::maxCells];
        int slotLast[64];
    } factors;
    struct Signatures {
        // 分量来自不同的已选中心或零区，已付首开至多另占一个。
        unsigned long long skipped[Schedule::signatureCapacity * Board::maxCells], selected[Schedule::signatureCapacity * Board::maxCells], canonical[Schedule::signatureCapacity * Board::maxCells];
        int offsets[Board::maxCells];
    } signatures;
    FactorTable factorTables[2];
    ConnectivityPool connectivityPools[2];
    mss::vector<Connection> transitions;

    struct Pruning {
        struct Item {
            mss::size_t entry; // 条目在当前前沿表中的下标。
            int primary, quasiScore;
            uint8_t baseHits;
            uint8_t flagHits;
            bool dominated;

            bool keyBefore(const Item &other) const {
                if (primary != other.primary) return primary < other.primary;
                // cost = primary - baseHits。同代价时再优先多付旗的状态。
                if (baseHits != other.baseHits) return baseHits > other.baseHits;
                return flagHits > other.flagHits;
            }
        };
        struct Bucket {
            mss::size_t first, last, size; // 签名链用编号加一，零表示链尾或空桶。
        };
        struct State {
            mss::size_t bucket, count; // 当前签名的分桶和去重前的状态数。
            mss::size_t next;
            vectorPool<Item>::vector items; // 当前签名的条目段，排序后原地压紧同签名剪枝的存活项。
            mss::size_t populationOffset;
            unsigned long long contactPairs; // 相同分量中的接触位置对，仅作粗细关系的快速排除。
            int components, minQuasi, minCost;
        };

        struct UnionSignature {
            unsigned long long words[Schedule::signatureCapacity];
            bool operator==(const UnionSignature &) const = default;
        };
        struct UnionHash {
            unsigned long long operator()(const UnionSignature &reach) const {
                unsigned long long hash = splitmix64(reach.words[0]);
                for (int i = 1; i < Schedule::signatureCapacity; ++i)
                    if (reach.words[i]) hash = splitmix64(hash ^ reach.words[i]);
                return hash;
            }
        };

        // 危险：复用匹配和分量比较的缓冲。仅当前签名占用的前缀有效，各入口先写入再使用。
        struct {
            int fineMatch[Board::maxCells];
            bitMask<1> eligibleWord[64];
            bitMask<Schedule::signatureCapacity> eligibleWide[Board::maxCells];
            unsigned long long recovered[Schedule::signatureCapacity * Board::maxCells];
        } components;
        FlatHashTable<UnionSignature, mss::size_t, UnionHash> bucketByUnion;
        vector<Bucket> buckets;
        vector<State> states;
        vectorPool<Item> cached;
        vector<int> populations;
    } pruning;
};

MSS_NOINLINE FrontierSolver::Workspace &FrontierSolver::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

int FrontierSolver::prepare(const ClickGraph &model, Schedule &schedule, const int *singleCells) {
    Workspace &workspace = getWorkspace();
    {
        using FactorLayer = Schedule::FactorLayer;
        FactorLayer (&layers)[Board::maxCells] = schedule.layers;
        Workspace::Factors::Factor (&ranges)[Board::maxCells] = workspace.factors.ranges;
        int (&slotLast)[64] = workspace.factors.slotLast;
        int count = 0, width = 0;
        for (bool flag : {true, false}) {
            const ClickGraph::Scopes &scopes = flag ? model.mineScopes : model.singleScopes;
            for (int i = 0; i < scopes.size(); ++i) {
                const span<const int> scope = scopes[i];
                if (scope.size) ranges[count++] = {i, scope[0], scope[scope.size - 1], flag};
            }
        }
        std::sort(ranges, ranges + count, [](const Workspace::Factors::Factor &a, const Workspace::Factors::Factor &b) {
            if (a.first != b.first) return a.first < b.first;
            if (a.last != b.last) return a.last < b.last;
            if (a.flag != b.flag) return a.flag;
            return a.index < b.index;
        });

        const int centers = model.candidates.size;
        std::fill_n(layers, centers, FactorLayer{});
        for (int i = 0; i < count; ++i) {
            const Workspace::Factors::Factor &factor = ranges[i];
            const bool flag = factor.flag;
            const span<const int> scope = flag ? model.mineScopes[factor.index] : model.singleScopes[factor.index];
            const int first = factor.first, last = factor.last;
            int slot = 0;
            while (slot < width && slotLast[slot] >= first) ++slot;
            assert_(slot < 64, "DOM 活跃因子超过一个字");
            if (slot == width) ++width;
            slotLast[slot] = last;
            const unsigned long long bit = 1ULL << slot;
            for (int center : scope) (flag ? layers[center].flagMember : layers[center].baseMember) |= bit;
            if (!flag && singleCells)
                for (int center : scope)
                    if (model.candidates[center] == singleCells[factor.index]) layers[center].ownBase = bit;
            if (!flag) ++layers[first].futureCredits;
            for (int center = first; center < last; ++center) {
                layers[center].activeAfter |= bit;
                if (!flag) layers[center].baseAfter |= bit;
            }
        }
    }

    using Contacts = Schedule::Contacts;
    Contacts &contacts = schedule.contacts;
    constexpr int signatureCapacity = Schedule::signatureCapacity;
    const int q = model.candidates.size;
    int (&firstContact)[Board::maxCells] = contacts.firstContact;
    std::fill_n(firstContact, q, q);
    for (int i = 0; i < q; ++i) {
        for (int other : model.neighbors[i]) {
            if (other <= i) continue;
            firstContact[other] = std::min(firstContact[other], i);
        }
    }
    for (int z = 0; z < model.zeroScopes.size(); ++z) {
        const span<const int> scope = model.zeroScopes[z];
        if (!scope.size) continue;
        for (int candidate : scope) firstContact[candidate] = std::min(firstContact[candidate], scope[0]);
    }
    int (&contactOrder)[Board::maxCells] = contacts.contactOrder;
    int (&connectivitySlot)[Board::maxCells] = contacts.slot;
    int contactCount = 0;
    for (int i = 0; i < q; ++i) {
        if (firstContact[i] < q) contactOrder[contactCount++] = i;
        else connectivitySlot[i] = -1;
    }
    std::sort(contactOrder, contactOrder + contactCount, [&](int a, int b) {
        return firstContact[a] != firstContact[b] ? firstContact[a] < firstContact[b] : a < b;
    });
    int (&slotLast)[Board::maxCells] = contacts.slotLast;
    int slotCount = 0;
    for (int at = 0; at < contactCount; ++at) {
        const int candidate = contactOrder[at];
        int slot = 0;
        while (slot < slotCount && slotLast[slot] >= firstContact[candidate]) ++slot;
        if (slot == slotCount) ++slotCount;
        slotLast[slot] = candidate;
        connectivitySlot[candidate] = slot;
    }
    const int signatureWords = std::max(1, (slotCount + 63) / 64);
    unsigned long long (&compactFuture)[Board::maxCells][signatureCapacity] = contacts.compactFuture;

    for (int i = 0; i < q; ++i) {
        std::fill_n(compactFuture[i], signatureWords, 0);
        for (int other : model.neighbors[i]) {
            if (other <= i) continue;
            const int slot = connectivitySlot[other];
            compactFuture[i][slot / 64] |= 1ULL << (slot % 64);
        }
    }

    Contacts::Opening (&openings)[Board::maxCells] = contacts.openings;
    int (&firstOpening)[Board::maxCells] = contacts.firstOpening;
    int (&openingCount)[Board::maxCells] = contacts.openingCount;
    std::fill_n(firstOpening, q, -1);
    std::fill_n(openingCount, q, 0);
    for (int z = model.zeroScopes.size() - 1; z >= 0; --z) {
        const span<const int> scope = model.zeroScopes[z];
        if (!scope.size) continue;
        const int at = scope[0];
        Contacts::Opening &entry = openings[z];
        entry = {{}, firstOpening[at]};
        // 零区内每个中心都接通该区剩余的中心，逆序累积一次即可。
        for (int i = scope.size - 1; i >= 0; --i) {
            const int candidate = scope[i];
            for (int w = 0; w < signatureWords; ++w) compactFuture[candidate][w] |= entry.words[w];
            const int slot = connectivitySlot[candidate];
            entry.words[slot / 64] |= 1ULL << (slot % 64);
        }
        firstOpening[at] = z;
        ++openingCount[at];
    }
    return signatureWords;
}

struct FrontierSolver::Dominance {
    using FactorTable = Workspace::FactorTable;
    using Signature = Workspace::Signature;
    using ConnectivityPool = Workspace::ConnectivityPool;
    using Item = Workspace::Pruning::Item;

    bool coarsens(Signature coarse, Signature fine, int signatureWords);
    bool exactQuotient(Signature coarse, Signature fine, int signatureWords);
    void prune(FactorTable &table, unsigned long long baseMask, const ConnectivityPool &pool, int signatureWords);

  private:
    template <int MatchWords, int FixedWords, bool exact = false> bool containsComponents(Signature coarse, Signature fine, int words);
    template <int Words> bool augment(span<const bitMask<Words>> eligible, span<int> match, int candidate, bitMask<Words> &seen);
    bool contains(Signature outer, Signature inner) const;
    template <int FixedWords> int mergePenaltyImpl(Signature a, Signature b, int runtimeWords, int limit);
    int mergePenalty(Signature a, Signature b, int signatureWords, int limit);
    bool penaltyAtMost(unsigned long long candidate, unsigned long long other, unsigned long long baseMask, int allowance);
    struct TargetBounds { int cost, quasi; };
    bool dominates(const Item &candidate, const Item &target, const vector<FactorTable::Entry> &entries, unsigned long long baseMask, int extraSeeds = 0);
    TargetBounds targetBounds(const vector<Item> &items, mss::size_t begin, mss::size_t end,
                              const vector<FactorTable::Entry> &entries);
};

// 中级空盘抽图原型。两张小表分别跟踪六个原始旗/数字位和两个零区位。
// 对同一双击，两份费用之和始终为一击。允许两表各自选招可得到下界。
struct FrontierSolver::RemainingClickBound {
    using Word = unsigned long long;
    enum {width = 6, mask = 63, centers = 256, scale = 4};
    struct Layer {
        unsigned flags, bases, active, openedZeros;
        int selectCost, freeBases;
    };
    struct Part {
        Layer layers[centers];
        short cost[centers + 1][256];
    } parts[2];
    Word untrackedBases[centers];

    int prepare(const ClickGraph &graph, const FrontierSolver::Schedule &schedule) {
        const int count = graph.candidates.size;
        const Word keep = (1ULL << (2 * width)) - 1;
        for (Part &part : parts) std::fill_n(part.layers, count, Layer{});
        for (int i = 0; i < count; ++i) {
            const FrontierSolver::Schedule::FactorLayer &f = schedule.layers[i];
            const Word before = i ? schedule.layers[i - 1].activeAfter : 0;
            // 双击不能揭开自己的中心。未来单独使用该中心仍须为它付一次起手。
            const Word bases = f.baseMember & ~f.ownBase;
            for (int p = 0; p < 2; ++p) {
                Layer &l = parts[p].layers[i];
                l.flags = (f.flagMember >> (p * width)) & mask;
                l.bases = (bases >> (p * width)) & mask;
                l.active = (f.activeAfter >> (p * width)) & mask;
            }
            // 未跟踪的旗只向首次可用的中心收费；跨层数字在首次可用时先发放抵扣。
            Layer &first = parts[0].layers[i];
            first.selectCost = scale * (CountBits()(f.flagMember & ~before & ~keep) - CountBits()(bases & ~(before | f.activeAfter) & ~keep));
            first.freeBases = scale * CountBits()(f.baseMember & ~before & f.activeAfter & ~keep);
            untrackedBases[i] = f.baseAfter & ~keep;
        }
        struct Range { int first, last, region; };
        Range ranges[centers];
        int used = 0;
        for (int z = 0; z < graph.zeroScopes.size(); ++z) {
            const span<const int> scope = graph.zeroScopes[z];
            if (!scope.size) continue;
            if (scope.size == 1) parts[0].layers[scope[0]].selectCost -= scale;
            else ranges[used++] = {scope[0], scope[scope.size - 1], z};
        }
        std::sort(ranges, ranges + used, [](const Range &x, const Range &y) { return x.last - x.first < y.last - y.first; });
        unsigned busy[centers]{};
        for (int j = 0; j < used; ++j) {
            const Range &r = ranges[j];
            unsigned occupied = 0;
            for (int i = r.first; i <= r.last; ++i) occupied |= busy[i];
            const unsigned available = 15u & ~occupied;
            if (!available) {
                parts[0].layers[r.first].freeBases += scale;
                continue;
            }
            const unsigned slot = std::countr_zero(available), bit = 1u << (width + slot / 2);
            Part &part = parts[slot % 2];
            for (int i = r.first; i <= r.last; ++i) busy[i] |= 1u << slot;
            for (int i = r.first; i < r.last; ++i) {
                part.layers[i].openedZeros |= bit;
                part.layers[i].active |= bit;
            }
            for (int id : graph.zeroScopes[r.region]) part.layers[id].bases |= bit;
        }
        parts[0].cost[count][0] = parts[1].cost[count][0] = 0;
        for (int i = count - 1; i >= 0; --i) {
            Layer &a = parts[0].layers[i], &b = parts[1].layers[i];
            int share;
            if (!b.flags && !b.bases) share = scale;
            else if (!a.flags && !a.bases) share = 0;
            else share = std::clamp(2 + CountBits()(a.bases) - CountBits()(a.flags) - CountBits()(b.bases) + CountBits()(b.flags), 0, scale + 0);
            a.selectCost += share;
            b.selectCost += scale - share;
            int difference[2]{};
            for (int p = 0; p < 2; ++p) {
                const Part &part = parts[p];
                const Layer &l = part.layers[i];
                const unsigned before = i ? part.layers[i - 1].active : 0;
                for (unsigned h : {0u, before}) {
                    const int take = l.selectCost + scale * (CountBits()(l.flags & ~h) - CountBits()(l.bases & ~h));
                    difference[p] += take + part.cost[i + 1][(h | l.flags | l.bases) & l.active] - part.cost[i + 1][h & l.active];
                }
            }
            // 在两种边界状态下估计选与不选的代价差；转移费用时仅改变分摊。
            const int transfer = std::clamp((difference[1] - difference[0]) / 4, -20, 20);
            a.selectCost += transfer;
            b.selectCost -= transfer;
            for (Part &part : parts) {
                const Layer &l = part.layers[i];
                const unsigned before = i ? part.layers[i - 1].active : 0;
                unsigned h = before;
                for (;;) {
                    const int take = l.selectCost + scale * (CountBits()(l.flags & ~h) - CountBits()(l.bases & ~h)) +
                                     part.cost[i + 1][(h | l.flags | l.bases) & l.active];
                    part.cost[i][h] = (short)(std::min(take, (int)part.cost[i + 1][h & l.active]) - l.freeBases);
                    if (!h) break;
                    h = (h - 1) & before;
                }
            }
        }
        return parts[0].cost[0][0] + parts[1].cost[0][0];
    }

    int after(int i, Word hits, bool connected) const {
        const unsigned a = (hits & mask) | parts[0].layers[i].openedZeros;
        const unsigned b = ((hits >> width) & mask) | parts[1].layers[i].openedZeros;
        // 已引入零区已在精确前缀扣过。活跃分量最终至少还须结算一次。
        return parts[0].cost[i + 1][a] + parts[1].cost[i + 1][b] +
               scale * ((int)connected - CountBits()(untrackedBases[i] & ~hits));
    }
};

struct FrontierSolver::Step {
    using FactorTable = Workspace::FactorTable;
    using Signature = Workspace::Signature;
    using ConnectivityPool = Workspace::ConnectivityPool;
    using Entry = FactorTable::Entry;
    using Connection = Workspace::Connection;
    using ComponentProjection = Workspace::ComponentProjection;
    static constexpr int noBound = std::numeric_limits<int>::max();

    const Schedule::Contacts &contacts;
    const Schedule::FactorLayer &factors;
    int candidate, words, budget;
    bool bounded;
    const RemainingClickBound *remaining;

    template <int fixedWords>
    Connection::Transition intern(ComponentProjection &part, ConnectivityPool &next, Workspace::Signatures &signatures) const {
        const span<unsigned long long> data{part.buffer, part.size};
        mss::size_t id;
        if constexpr (fixedWords == 1) {
            id = next.internWord({data.data, data.size});
        } else {
            int (&offsets)[Board::maxCells] = signatures.offsets;
            unsigned long long (&ordered)[Schedule::signatureCapacity * Board::maxCells] = signatures.canonical;
            const int components = part.size / words;
            for (int i = 0; i < components; ++i) offsets[i] = i * words;
            std::sort(offsets, offsets + components, [&](int a, int b) {
                return std::lexicographical_compare(data.begin() + a, data.begin() + a + words, data.begin() + b, data.begin() + b + words);
            });
            for (int i = 0; i < components; ++i) std::copy_n(data.begin() + offsets[i], words, ordered + i * words);
            id = next.intern({ordered, part.size});
        }
        return {id, part.closed, splitmix64(id)};
    }

    template <int fixedWords>
    void extend(Signature before, ConnectivityPool &next, Connection &connection, Workspace::Signatures &signatures) const {
        Workspace::ContactProjection<fixedWords> projection(words, contacts.slot[candidate], {contacts.compactFuture[candidate], words},
            signatures.skipped, signatures.selected);
        for (int offset = 0; offset < before.size; offset += projection.words) projection.add(before.subspan(offset, words));
        for (int seed = contacts.firstOpening[candidate]; seed >= 0; seed = contacts.openings[seed].next)
            projection.add({contacts.openings[seed].words, words});
        projection.finish();
        connection.branch[0] = intern<fixedWords>(projection.skip, next, signatures);
        connection.branch[1] = intern<fixedWords>(projection.take, next, signatures);
    }

    bool sameContacts(Signature a, Signature b) const {
        for (int word = 0; word < words; ++word) {
            unsigned long long seenOnSkip = 0, seenOnTake = 0;
            for (int i = word; i < a.size; i += words) seenOnSkip |= a[i];
            for (int i = word; i < b.size; i += words) seenOnTake |= b[i];
            if (seenOnSkip != seenOnTake) return false;
        }
        return true;
    }

    void connectionAt(Signature before, ConnectivityPool &next, Connection &connection, Workspace::Signatures &signatures) const {
        if (words == 1) extend<1>(before, next, connection, signatures);
        else extend<0>(before, next, connection, signatures);
        connection.ready = true;
        const mss::size_t skipId = connection.branch[0].connectivityId, takeId = connection.branch[1].connectivityId;
        int (&penalty)[2] = connection.penalty;
        if (skipId == takeId) {
            penalty[0] = penalty[1] = 0;
            return;
        }
        penalty[0] = penalty[1] = noBound;
        const Signature skip = next[skipId], take = next[takeId];
        if (!sameContacts(skip, take)) return;

        Dominance dominance;
        if (dominance.coarsens(skip, take, words)) penalty[0] = 0;
        else if (dominance.exactQuotient(take, skip, words)) penalty[0] = (skip.size - take.size) / words;
        if (dominance.coarsens(take, skip, words)) penalty[1] = 0;
        else if (dominance.exactQuotient(skip, take, words)) penalty[1] = (take.size - skip.size) / words;
    }

    void append(const Entry &entry, const Connection &connection, FactorTable &next) const {
        const unsigned long long flags = factors.flagMember, bases = factors.baseMember;
        const unsigned long long oldHits = entry.hits;
        const unsigned long long paidFlags = flags & ~oldHits, gainedBases = bases & ~oldHits;
        const unsigned long long active = factors.activeAfter;
        const int extra = CountBits()(paidFlags) - CountBits()(gainedBases);
        const Connection::Transition (&branch)[2] = connection.branch;
        const int (&penalty)[2] = connection.penalty;
        const int delta = 1 + branch[1].closed - branch[0].closed + extra;
        int first = 0, last = 1;
        // 只补偿后续还能改变的因子。两种分支等价时先保留跳过。
        if (penalty[0] != noBound && delta >= penalty[0] + CountBits()(paidFlags & active)) last = 0;
        else if (penalty[1] != noBound && -delta >= penalty[1] + CountBits()(gainedBases & active)) first = 1;
        const int previous = entry.cost - contacts.openingCount[candidate];
        for (int selected = first; selected <= last; ++selected) {
            const unsigned long long hits = (oldHits | (selected ? flags | bases : 0)) & active;
            const Connection::Transition &follow = branch[selected];
            const int cost = previous + follow.closed + (selected ? 1 + extra : 0);
            const int refund = factors.futureCredits + CountBits()(factors.baseAfter & ~hits);
            if (bounded && cost - refund > budget) continue;
            if (remaining && 4 * (cost - budget) + remaining->after(candidate, hits, follow.connectivityId != 0) > 0) continue;
            next.add(follow.connectivityId, hits, splitmix64(follow.hashSeed ^ hits), cost);
        }
    }

    bool advance(FactorTable &current, const ConnectivityPool &pool, FactorTable &next, ConnectivityPool &nextPool) const {
        Workspace &workspace = FrontierSolver().getWorkspace();
        vector<Connection> &transitions = workspace.transitions;
        Workspace::Signatures &signatures = workspace.signatures;
        next.reset(current.live * 2 + 16);
        nextPool.reset(pool.entries.size * 2 + 16);
        transitions.resize(pool.entries.size);
        for (mss::size_t id = 0; id < (mss::size_t)transitions.size; ++id) transitions[id].ready = false;
        for (mss::size_t i = 0; i < (mss::size_t)current.entries.size; ++i) {
            const Entry &entry = current.entries[i];
            if (!entry.alive) continue;
            const mss::size_t id = entry.connectivityId;
            Connection &connection = transitions[id];
            if (!connection.ready) connectionAt(pool[id], nextPool, connection, signatures);
            append(entry, connection, next);
        }
        return next.live != 0;
    }
};

// 比较未覆盖的编号格和已支付的旗，求两种因子状态的最大额外代价。
bool FrontierSolver::Dominance::penaltyAtMost(unsigned long long candidate, unsigned long long other,
                                      unsigned long long baseMask, int allowance) {
    const unsigned long long candidateGood = candidate ^ baseMask;
    const unsigned long long otherGood = other ^ baseMask;
    return CountBits()(otherGood & ~candidateGood) <= allowance;
}

template <int Words>
bool FrontierSolver::Dominance::augment(span<const bitMask<Words>> eligible, span<int> match, int candidate, bitMask<Words> &seen) {
    for (bitMask<Words> choices = eligible[candidate] & ~seen; choices.any(); choices = eligible[candidate] & ~seen) {
        const int fine = choices.firstSetBit();
        seen.set(fine);
        if (match[fine] < 0 || augment(eligible, match, match[fine], seen)) {
            match[fine] = candidate;
            return true;
        }
    }
    return false;
}

bool FrontierSolver::Dominance::contains(Signature outer, Signature inner) const {
    for (int i = 0; i < outer.size; ++i)
        if (inner[i] & ~outer[i]) return false;
    return true;
}

// 粗划分要求每个粗分量匹配不同的细分量。精确合并还要求归属唯一，并集能还原粗分量。
template <int MatchWords, int FixedWords, bool exact>
bool FrontierSolver::Dominance::containsComponents(Signature coarse, Signature fine, int runtimeWords) {
    const int words = FixedWords ? FixedWords : runtimeWords;
    const int count = coarse.size / words, total = fine.size / words;
    Workspace &workspace = FrontierSolver().getWorkspace();
    const span<int> match{workspace.pruning.components.fineMatch, total};
    const span<unsigned long long> recovered{workspace.pruning.components.recovered, coarse.size};
    span<bitMask<MatchWords>> eligible;
    if constexpr (MatchWords == 1) eligible = {workspace.pruning.components.eligibleWord, count};
    else eligible = {workspace.pruning.components.eligibleWide, count};
    if constexpr (exact) std::fill_n(recovered.begin(), coarse.size, 0);
    else std::fill_n(eligible.begin(), count, bitMask<MatchWords>{});

    for (int f = 0; f < total; ++f) {
        const Signature component = fine.subspan(f * words, words);
        int parent = count;
        for (int c = 0; c < count; ++c) {
            if (!contains(coarse.subspan(c * words, words), component)) continue;
            if constexpr (exact) {
                if (parent != count) return false;
            } else eligible[c].set(f);
            parent = c;
        }
        if (parent == count) return false;
        if constexpr (exact)
            for (int w = 0; w < words; ++w) recovered[parent * words + w] |= component[w];
    }
    if constexpr (exact) return std::equal(recovered.begin(), recovered.end(), coarse.begin());
    std::fill_n(match.begin(), total, -1);
    for (int c = 0; c < count; ++c) {
        bitMask<MatchWords> seen;
        if (!augment(span<const bitMask<MatchWords>>{eligible.data, count}, match, c, seen)) return false;
    }
    return true;
}

bool FrontierSolver::Dominance::coarsens(Signature coarse, Signature fine, int words) {
    if (coarse.size > fine.size) return false;
    if (!coarse.size) return !fine.size;
    if (fine.size / words > 64) return containsComponents<Schedule::signatureCapacity, 0>(coarse, fine, words);
    if (words == 1) return containsComponents<1, 1>(coarse, fine, 1);
    return containsComponents<1, 0>(coarse, fine, words);
}

bool FrontierSolver::Dominance::exactQuotient(Signature coarse, Signature fine, int words) {
    if (!coarse.size || coarse.size >= fine.size) return false;
    // 两种签名的总可达集合相同。
    if (coarse.size == words) return true;
    return words == 1 ? containsComponents<1, 1, true>(coarse, fine, 1) : containsComponents<1, 0, true>(coarse, fine, words);
}

// 两侧总可达集合相同，沿重叠关系合并后得到共同的粗划分。A 比 B 最多多付 A 的分量数减共同分量数次起手点击。
template <int FixedWords>
int FrontierSolver::Dominance::mergePenaltyImpl(Signature a,
                                      Signature b,
                                      int runtimeWords, int maximumPenalty) {
    const int words = FixedWords ? FixedWords : runtimeWords;
    const int na = a.size / words;
    const int nb = b.size / words;
    if (na + nb > 128) return std::numeric_limits<int>::max();
    // B 的连通组已覆盖所有接触位置，随后并入 A 时只会减少分量。
    constexpr int capacity = 128;
    constexpr int maxWords = Schedule::signatureCapacity;
    unsigned long long joined[capacity * (FixedWords ? FixedWords : maxWords)];
    int groups = 0;
    constexpr int unreachable = std::numeric_limits<int>::max();
    for (Signature signature : {b, a}) {
        for (int offset = 0; offset < signature.size; offset += words) {
            unsigned long long component[Schedule::signatureCapacity];
            std::copy_n(signature.data + offset, words, component);
            for (int i = 0; i < groups;) {
                const span<unsigned long long> group{joined + i * words, words};
                unsigned long long overlap = 0;
                for (int w = 0; w < words; ++w) overlap |= component[w] & group[w];
                if (!overlap) { ++i; continue; }
                for (int w = 0; w < words; ++w) component[w] |= group[w];
                --groups;
                if (i < groups) std::copy_n(joined + groups * words, words, group.begin());
            }
            std::copy_n(component, words, joined + groups++ * words);
        }
        if (na - groups > maximumPenalty) return unreachable;
        if (groups == 1) return na - 1;
    }
    return na - groups;
}

int FrontierSolver::Dominance::mergePenalty(Signature a,
                                      Signature b,
                                      int signatureWords,
                                      int maximumPenalty) {
    if (signatureWords == 1)
        return mergePenaltyImpl<1>(a, b, 1, maximumPenalty);
    return mergePenaltyImpl<0>(a, b, signatureWords, maximumPenalty);
}

bool FrontierSolver::Dominance::dominates(const Item &candidate, const Item &target, const vector<FactorTable::Entry> &entries, unsigned long long baseMask, int extraSeeds) {
    const FactorTable::Entry &from = entries[candidate.entry], &to = entries[target.entry];
    const int allowance = to.cost - from.cost - extraSeeds;
    if (allowance < 0) return false;
    // 因子数量差给出额外代价的下界，先据此排除不可支配的比较。
    const int lowerBound =
        std::max(0, target.flagHits - candidate.flagHits) +
        std::max(0, candidate.baseHits - target.baseHits);
    if (lowerBound > allowance) return false;
    return penaltyAtMost(
        from.hits, to.hits,
        baseMask, allowance);
}

FrontierSolver::Dominance::TargetBounds FrontierSolver::Dominance::targetBounds(
    const vector<Item> &items, mss::size_t begin, mss::size_t end, const vector<FactorTable::Entry> &entries) {
    TargetBounds bounds{std::numeric_limits<int>::min(), std::numeric_limits<int>::min()};
    for (mss::size_t i = begin; i < end; ++i) {
        const Item &target = items[i];
        if (target.dominated) continue;
        bounds.cost = std::max(bounds.cost, entries[target.entry].cost);
        bounds.quasi = std::max(bounds.quasi, target.quasiScore);
    }
    return bounds;
}

void FrontierSolver::Dominance::prune(FactorTable &table, unsigned long long baseMask, const ConnectivityPool &pool, int words) {
    if (table.live < 2) return;
    using Pruning = Workspace::Pruning;
    using Bucket = Pruning::Bucket;
    using State = Workspace::Pruning::State;
    using Reach = Workspace::Pruning::UnionSignature;
    using ReachHash = Workspace::Pruning::UnionHash;
    Workspace &workspace = FrontierSolver().getWorkspace();
    const mss::size_t count = pool.entries.size;
    vector<State> &states = workspace.pruning.states;
    vector<Bucket> &buckets = workspace.pruning.buckets;
    vectorPool<Item> &cached = workspace.pruning.cached;
    FlatHashTable<Reach, mss::size_t, ReachHash> &lookup = workspace.pruning.bucketByUnion;
    states.resize(count);
    std::fill_n(states.data, count, State{});
    for (mss::size_t i = 0; i < (mss::size_t)table.entries.size; ++i)
        if (table.entries[i].alive) ++states[table.entries[i].connectivityId].count;

    // 总可达集合用于跨签名比较。每个精确签名单独分配条目段。
    lookup.clear();
    lookup.reserve(count);
    buckets.size = 0;
    mss::size_t itemOffset = 0, populationCount = 0;
    for (mss::size_t id = 0; id < count; ++id) {
        State &state = states[id];
        if (!state.count) continue;
        const Signature signature = pool[id];
        Reach reach{};
        for (int i = 0; i < signature.size; i += words)
            for (int w = 0; w < words; ++w) reach.words[w] |= signature[i + w];
        mss::size_t &index = lookup[reach];
        if (!index) {
            buckets.push_back({});
            index = buckets.size;
        }
        state.bucket = index - 1;
        state.items.offset = itemOffset;
        itemOffset += state.count;
        state.components = signature.size / words;
        state.populationOffset = populationCount;
        populationCount += state.components;
        Bucket &bucket = buckets[state.bucket];
        if (bucket.last) states[bucket.last - 1].next = id + 1;
        else bucket.first = id + 1;
        bucket.last = id + 1;
        ++bucket.size;
    }
    cached.data.resize(table.live);
    for (mss::size_t i = 0; i < (mss::size_t)table.entries.size; ++i) {
        FactorTable::Entry &entry = table.entries[i];
        if (!entry.alive) continue;
        const int bases = CountBits()(entry.hits & baseMask), flags = CountBits()(entry.hits) - bases;
        vectorPool<Item>::vector &part = states[entry.connectivityId].items;
        cached.data[part.offset + part.count++] = {i, entry.cost + bases, entry.cost + bases - flags,
                                                    (uint8_t)bases, (uint8_t)flags, false};
    }
    // 同签名只需各自排序，跨签名比较也只读取各自有序的前缀。
    for (mss::size_t id = 0; id < count; ++id) {
        State &state = states[id];
        vectorPool<Item>::vector &kept = state.items;
        const mss::size_t offset = kept.offset, size = kept.count;
        if (!size) continue;
        Item *const first = cached.data.data + offset;
        constexpr int insertionLimit = 12;
        if (size > insertionLimit) std::sort(first, first + size, [](const Item &a, const Item &b) { return a.keyBefore(b); });
        else {
            for (int j = 1; j < (int)size; ++j) {
                const Item value = first[j];
                int at = j;
                while (at && value.keyBefore(first[at - 1])) {
                    first[at] = first[at - 1];
                    --at;
                }
                first[at] = value;
            }
        }
        kept.count = 0;
        for (mss::size_t i = offset, end = offset + size; i < end; ++i) {
            const Item item = cached.data[i];
            FactorTable::Entry &entry = table.entries[item.entry];
            bool dominated = false;
            for (const Item &prior : cached.span(kept)) {
                if (!dominates(prior, item, table.entries, baseMask)) continue;
                table.erase(entry);
                dominated = true;
                break;
            }
            if (dominated) continue;
            state.minCost = kept.count ? std::min(state.minCost, entry.cost) : entry.cost;
            state.minQuasi = kept.count ? std::min(state.minQuasi, item.quasiScore) : item.quasiScore;
            cached.data[kept.offset + kept.count++] = item;
        }
    }

    // 把分量大小排好，先以大小关系排除不可能的粗细配对。
    vector<int> &populations = workspace.pruning.populations;
    populations.resize(populationCount);
    for (mss::size_t id = 0; id < count; ++id) {
        State &state = states[id];
        if (!state.components) continue;
        const Signature signature = pool[id];
        const span<int> at{populations.data + state.populationOffset, state.components};
        if (words == 1 && buckets[state.bucket].size >= 64) {
            for (unsigned long long component : signature)
                for (unsigned long long rest = component; rest; rest &= rest - 1)
                    state.contactPairs |= std::rotl(rest & (rest - 1), 17 * std::countr_zero(rest));
        }
        for (int i = 0; i < state.components; ++i) {
            at[i] = 0;
            for (int w = 0; w < words; ++w) at[i] += CountBits()(signature[i * words + w]);
        }
        if (state.components > 1) std::sort(at.begin(), at.end());
    }

    // 同一总可达集合内比较不同签名。跨签名判为支配后，仍保留原条目作为其他比较的依据。
    for (mss::size_t id = 0; id < count; ++id) {
        const State &fine = states[id];
        if (!fine.items.count) continue;
        const Bucket &bucket = buckets[fine.bucket];
        if (bucket.size < 2) continue;
        const mss::size_t begin = fine.items.offset;
        mss::size_t endTarget = begin + fine.items.count;
        TargetBounds maximum = targetBounds(cached.data, begin, endTarget, table.entries);
        const Signature signature = pool[id];
        const span<const int> small{populations.data + fine.populationOffset, fine.components};
        for (mss::size_t link = bucket.first; link; link = states[link - 1].next) {
            const mss::size_t priorId = link - 1;
            if (priorId == id) continue;
            const State &prior = states[priorId];
            const mss::size_t from = prior.items.offset, end = from + prior.items.count;
            const Item &lowest = cached.data[from], &highest = cached.data[endTarget - 1];
            const int first = lowest.primary, last = highest.primary;
            if (first > last || prior.minCost > maximum.cost || prior.minQuasi > maximum.quasi) continue;
            const Signature other = pool[priorId];
            bool coarser = false;
            if (prior.components && prior.components <= fine.components && !(fine.contactPairs & ~prior.contactPairs) &&
                !highest.keyBefore(lowest)) {
                const span<const int> large{populations.data + prior.populationOffset, prior.components};
                int i = 0;
                if (small[fine.components - 1] <= large[prior.components - 1])
                    while (i < prior.components && small[i] <= large[i]) ++i;
                coarser = i == prior.components && (i == 1 || coarsens(other, signature, words));
            }
            int extra = 0;
            if (!coarser) {
                // 非零补偿要求更低的成本，避免循环删除。先用现存目标的上界约束合并。
                const int limit = std::min({maximum.cost - prior.minCost, maximum.quasi - prior.minQuasi, last - first});
                extra = std::max(1, prior.components - fine.components);
                if (extra > limit) continue;
                if (!exactQuotient(signature, other, words)) {
                    extra = mergePenalty(other, signature, words, limit);
                    if (extra <= 0 || extra == std::numeric_limits<int>::max() || extra > limit) continue;
                }
            }
            mss::size_t eligible = from;
            bool removed = false;
            for (mss::size_t i = begin; i < endTarget; ++i) {
                Item &target = cached.data[i];
                if (target.dominated) continue;
                // 按目标主键顺序推进前缀。补偿为零时保留原有的同价先后。
                while (eligible != end) {
                    const Item &item = cached.data[eligible];
                    if (extra ? item.primary + extra > target.primary : target.keyBefore(item)) break;
                    ++eligible;
                }
                for (mss::size_t p = from; p != eligible; ++p) {
                    if (!dominates(cached.data[p], target, table.entries, baseMask, extra)) continue;
                    table.erase(table.entries[target.entry]);
                    target.dominated = removed = true;
                    break;
                }
            }
            if (!removed) continue;
            while (endTarget > begin && cached.data[endTarget - 1].dominated) --endTarget;
            if (endTarget == begin) break;
            maximum = targetBounds(cached.data, begin, endTarget, table.entries);
        }
    }
}

ThrPDom::Result FrontierSolver::minimum(const ClickGraph &model, int budget, const int *singleCells) {
    using Outcome = ThrPDom::Result::Outcome;
    const int seed = model.prepaidSeed;
    budget += seed;
    const int initial = model.baseClicks();
    const int count = model.candidates.size;
    Workspace &workspace = getWorkspace();
    using FactorTable = Workspace::FactorTable;
    const int words = prepare(model, workspace.schedule, singleCells);
    Schedule::FactorLayer (&factors)[Board::maxCells] = workspace.schedule.layers;
    const Schedule::Contacts &contacts = workspace.schedule.contacts;
    for (int i = count - 1, later = 0; i >= 0; --i) {
        const int introduced = factors[i].futureCredits + contacts.openingCount[i];
        factors[i].futureCredits = later;
        later += introduced;
    }

    static thread_local RemainingClickBound bound;
    const RemainingClickBound *remaining = nullptr;
    if (singleCells && budget < initial) {
        if (4 * (initial - budget) + bound.prepare(model, workspace.schedule) > 0) return {Outcome::OverBudget, 0};
        remaining = &bound;
    }
    FactorTable (&layers)[2] = workspace.factorTables;
    Workspace::ConnectivityPool (&pools)[2] = workspace.connectivityPools;
    layers[0].reset(16);
    layers[0].add(0, 0, splitmix64(splitmix64(0)), initial);
    pools[0].reset(0);
    Dominance dominance;
    for (int i = 0; i < count; ++i) {
        const int current = i & 1, next = 1 - current;
        const Step step{.contacts = contacts, .factors = factors[i], .candidate = i, .words = words,
                        .budget = budget, .bounded = budget < initial, .remaining = remaining};
        if (!step.advance(layers[current], pools[current], layers[next], pools[next])) return {Outcome::OverBudget, 0};
        if (i % 2 == 1 || i + 1 == count) dominance.prune(layers[next], factors[i].baseAfter, pools[next], words);
    }

    const FactorTable &final = layers[count & 1];
    for (mss::size_t i = 0; i < (mss::size_t)final.entries.size; ++i) {
        const FactorTable::Entry &entry = final.entries[i];
        if (!entry.alive || entry.connectivityId || entry.hits) continue;
        if (entry.cost > budget) return {Outcome::OverBudget, 0};
        return {Outcome::Found, entry.cost - seed};
    }
    assert_(false, "DOM 前沿缺少终止状态");
    return {Outcome::OverBudget, 0};
}

} // 命名空间 mss::thrp::dom

namespace mss {

template <int Words> struct ThrPDom::Workspace {
    static constexpr int capacity = Words * 64;
    thrp::dom::ClickGraph graph, ordered;

    // 危险：建图只写本次存活的候选下标、当前零区栈和实际生成的基本单元。
    struct {
        int candidateId[capacity];
        int stack[capacity], scope[capacity], owners[capacity];
    } build;

    struct Bound {
        struct Unit {
            thrp::Cells<Words> covers; // 替代这次单开的双击中心。
            int breadth, overlap;
        };

        // 危险：避免为每盘初始化用不到的槽。rejects 先填剩余基本单元和存活候选对应的前缀。
        Unit units[capacity];
        struct Cover {
            thrp::Cells<Words> units;
            int gain, weight, left;
            unsigned int flags;
        } covers[capacity];
        int order[capacity];
    } bound;

    struct Center {
        thrp::Cells<Words> contacts, bases, flags;
        int privateFlags;
    };
    Center relation[capacity];

    struct {
        vector<int> rank, contactDelta, factorDelta;
        int order[capacity], best[capacity], byRank[capacity];
        int row[capacity], col[capacity];
    } sweep;
};

template <int Words> MSS_NOINLINE ThrPDom::Workspace<Words> &ThrPDom::getWorkspace() {
    static thread_local Workspace<Words> workspace;
    return workspace;
}

template <int Words> struct ThrPDom::GraphBuilder {
    using ClickGraph = thrp::dom::ClickGraph;
    using Cells = thrp::Cells<Words>;
    static constexpr int noCandidate = -1;

    const thrp::Board &board;
    const Cells &mines;
    const thrp::BoardState<Words> &boardState;

    int writeIds(const Cells &cells, const int (&candidateId)[Words * 64], int (&ids)[Words * 64]) const {
        int used = 0;
        cells.forEachSetBit([&](int cell) {
            if (candidateId[cell] >= 0) ids[used++] = candidateId[cell];
        });
        return used;
    }

    int adjacentIds(const thrp::Board::Neighbors &near, const int (&candidateId)[Words * 64], int (&ids)[Words * 64]) const {
        int used = 0;
        for (int i = 0, end = near.count; i < end; ++i) {
            const int next = near.cells[i];
            if (candidateId[next] >= 0) ids[used++] = candidateId[next];
        }
        return used;
    }

    bool build(ClickGraph &graph, int (&owners)[Words * 64], int (&candidateId)[Words * 64], int (&stack)[Words * 64],
               int (&scope)[Words * 64]) const {
        graph.clear();
        const vector<thrp::Board::Neighbors> &neighbors = board.neighbors();

        const Cells safe = Cells(board.cells) & ~mines;
        const Cells hidden = safe & ~boardState.revealed;
        Cells numbered;
        mines.forEachSetBit([&](int mine) {
            const thrp::Board::Neighbors &near = neighbors[mine];
            for (int i = 0, end = near.count; i < end; ++i) numbered.set(near.cells[i]);
        });
        numbered &= safe;
        const Cells zeros = safe & ~numbered;
        std::fill_n(candidateId, board.cells, noCandidate);
        graph.candidates.resize(numbered.popcount());
        int used = 0;
        numbered.forEachSetBit([&](int cell) {
            const thrp::Board::Neighbors &near = neighbors[cell];
            for (int i = 0, end = near.count; i < end; ++i) {
                if (!hidden.test(near.cells[i])) continue;
                candidateId[cell] = used;
                graph.candidates[used++] = cell;
                break;
            }
        });
        graph.candidates.size = used;
        for (int i = 0; i < used; ++i)
            graph.neighbors.append({scope, adjacentIds(neighbors[graph.candidates[i]], candidateId, scope)});

        // 零区按其中最小格号排序。只在仍盖住的零格之间传播，直接保留边界。
        Cells pending = zeros, borders;
        bool partial = false;
        while (pending.any()) {
            const int first = pending.firstSetBit();
            pending.reset(first);
            if (boardState.revealed.test(first)) {
                const thrp::Board::Neighbors &near = neighbors[first];
                for (int i = 0, end = near.count; i < end; ++i) partial |= hidden.test(near.cells[i]);
                continue;
            }
            Cells boundary;
            stack[0] = first;
            int queued = 1;
            while (queued) {
                const thrp::Board::Neighbors &near = neighbors[stack[--queued]];
                for (int i = 0, end = near.count; i < end; ++i) {
                    const int next = near.cells[i];
                    if (numbered.test(next)) boundary.set(next);
                    if (!pending.test(next) || !hidden.test(next)) continue;
                    pending.reset(next);
                    stack[queued++] = next;
                }
            }
            owners[graph.baseClicks()] = noCandidate;
            graph.zeroScopes.append({scope, writeIds(boundary, candidateId, scope)});
            borders |= boundary;
        }

        const int anchors = writeIds(boardState.revealed, candidateId, scope);
        if (anchors) {
            graph.prepaidSeed = true;
            owners[graph.baseClicks()] = noCandidate;
            graph.zeroScopes.append({scope, anchors});
        }

        mines.forEachSetBit([&](int cell) {
            const int count = boardState.flags.test(cell) ? 0 : adjacentIds(neighbors[cell], candidateId, scope);
            graph.mineScopes.append({scope, count});
        });
        (hidden & numbered & ~borders).forEachSetBit([&](int cell) {
            int count = adjacentIds(neighbors[cell], candidateId, scope);
            const int own = candidateId[cell];
            if (own != noCandidate) {
                const int offset = std::lower_bound(scope, scope + count, own) - scope;
                std::copy_backward(scope + offset, scope + count, scope + count + 1);
                scope[offset] = own;
                ++count;
            }
            owners[graph.baseClicks()] = own;
            graph.singleScopes.append({scope, count});
        });
        return partial;
    }
};

template <int Words> struct ThrPDom::Reduction {
    using ClickGraph = thrp::dom::ClickGraph;
    using Cells = thrp::Cells<Words>;
    using Unit = typename Workspace<Words>::Bound::Unit;
    using Cover = typename Workspace<Words>::Bound::Cover;
    static constexpr int flagCapacity = 16;
    // 840 能整除八邻域内所有可能的旗费分摊人数。
    static constexpr int scale = 840;

    bool fits(span<const Cover> covers, int units, int flagsLeft, unsigned int absent, unsigned int paid, int clicks) const {
        if (units <= clicks) return true;
        int byGain[9]{};
        Cells possible;
        for (const Cover &cover : covers) {
            if (!cover.gain || (cover.flags & absent) || CountBits()(cover.flags & ~paid) > flagsLeft) continue;
            possible |= cover.units;
            ++byGain[cover.gain];
        }
        const int limit = possible.popcount();
        int covered = 0;
        for (int gain = 8; gain > 1; --gain)
            for (int i = 0; i < byGain[gain] && covered < limit; ++i) {
                covered += gain;
                if (++units - std::min(covered, limit) <= clicks) return true;
            }
        return false;
    }

    bool rejects(const ClickGraph &graph, const Cells &mines, const Cells &flagged, const int (&owners)[Words * 64], int budget) const {
        const int count = graph.baseClicks() - graph.prepaidSeed;
        if (count <= budget) return false;
        Workspace<Words> &workspace = ThrPDom().getWorkspace<Words>();
        Unit (&units)[Words * 64] = workspace.bound.units;
        Cover (&covers)[Words * 64] = workspace.bound.covers;
        int (&order)[Words * 64] = workspace.bound.order;
        const int centers = graph.candidates.size, seed = graph.zeroScopes.size() - 1;
        std::fill_n(covers, centers, Cover{{}, 0, scale, 0, 0});
        for (int source = 0, index = 0; source < graph.baseClicks(); ++source) {
            if (graph.prepaidSeed && source == seed) continue;
            const span<const int> members = graph.baseScope(source);
            const int own = owners[source];
            Unit &unit = units[index];
            unit = {{}, members.size - (own >= 0), 0};
            order[index] = index;
            for (int id : members) {
                if (id == own) continue;
                unit.covers.set(id);
                covers[id].units.set(index);
                ++covers[id].gain;
            }
            ++index;
        }
        for (int i = 0; i < count; ++i) {
            Unit &unit = units[i];
            unit.covers.forEachSetBit([&](int id) { unit.overlap += covers[id].gain - 1; });
        }

        int flags = 0, at = 0;
        mines.forEachSetBit([&](int mine) {
            const span<const int> scope = graph.mineScopes[at++];
            if (flagged.test(mine)) return;
            const unsigned int bit = 1U << flags++;
            int sharing = 0;
            for (int id : scope) sharing += covers[id].gain != 0;
            if (!sharing) return;
            const int weight = scale / sharing;
            for (int id : scope) {
                if (!covers[id].gain) continue;
                covers[id].weight += weight;
                covers[id].flags |= bit;
            }
        });

        const int ceiling = budget * scale;
        // 尝试不同顺序分配覆盖权重，任一顺序的下界越过预算即可排除。
        for (int pass = 0; pass < 5; ++pass) {
            if (pass == 1) std::reverse(order, order + count);
            if (pass >= 2) std::sort(order, order + count, [&](int a, int b) {
                const Unit &x = units[a], &y = units[b];
                if (pass == 2 && x.overlap != y.overlap) return x.overlap < y.overlap;
                if (x.breadth != y.breadth) return x.breadth < y.breadth;
                if (x.overlap != y.overlap) return pass == 4 ? x.overlap > y.overlap : x.overlap < y.overlap;
                return a < b;
            });
            for (int id = 0; id < centers; ++id) covers[id].left = covers[id].weight;
            for (int i = 0, total = 0; i < count; ++i) {
                const Unit &unit = units[order[i]];
                int weight = scale;
                unit.covers.forEachSetBit([&](int id) { weight = std::min(weight, covers[id].left); });
                if ((total += weight) > ceiling) return true;
                unit.covers.forEachSetBit([&](int id) { covers[id].left -= weight; });
            }
        }

        for (int paid = 0; paid <= std::min(flags, budget); ++paid) {
            const int clicks = budget - paid;
            const span<const Cover> all{covers, centers};
            if (!fits(all, count, paid, 0, 0, clicks)) continue;
            int importance[flagCapacity]{};
            for (const Cover &cover : all) {
                if (cover.gain < 2 || CountBits()(cover.flags) > paid) continue;
                for (unsigned int bits = cover.flags; bits; bits &= bits - 1)
                    importance[std::countr_zero(bits)] += cover.gain - 1;
            }
            unsigned int check = 0;
            for (int i = 0; i < 2 && flags; ++i) {
                int &best = *std::max_element(importance, importance + flags);
                if (!best) break;
                check |= 1U << (&best - importance);
                best = 0;
            }
            if (!check) return false;
            const int untracked = flags - CountBits()(check);
            unsigned int used = check;
            for (;;) {
                const int left = paid - CountBits()(used);
                if (0 <= left && left <= untracked && fits(all, count, left, check ^ used, check, clicks)) return false;
                if (!used) break;
                used = (used - 1) & check;
            }
        }
        return true;
    }
    void order(const thrp::Board &board, const ClickGraph &graph, const Cells &keep, ClickGraph &output, bool tryGreedy) const;

    using Center = typename Workspace<Words>::Center;
    static constexpr int width = std::numeric_limits<unsigned long long>::digits - 1;

    struct IsolatedChords {
        const unsigned long long (&contacts)[width], (&coverage)[width];
        int threshold;

        bool exceeds(unsigned long long available, int used, unsigned long long hit) {
            const int covered = CountBits()(hit);
            if (used - covered > threshold) return true;
            if (used + CountBits()(available) - covered <= threshold) return false;

            int pivot = 0, degree = -1;
            for (unsigned long long pending = available; pending; pending &= pending - 1) {
                const int id = std::countr_zero(pending);
                const int count = CountBits()(contacts[id] & available);
                if (count <= degree) continue;
                pivot = id;
                degree = count;
            }
            available &= ~(1ULL << pivot);
            return exceeds(available & ~contacts[pivot], used + 1, hit | coverage[pivot]) || exceeds(available, used, hit);
        }
    };

    void removeSingles(const ClickGraph &graph, Center (&relation)[Words * 64], const Cells &active, Cells &keep) const {
        const int centers = graph.candidates.size;
        for (int id = 0; id < centers; ++id) relation[id].privateFlags = 0;
        for (int i = 0; i < graph.mineScopes.size(); ++i) {
            int owner = -1;
            for (int id : graph.mineScopes[i]) {
                if (!active.test(id)) continue;
                if (owner >= 0) { owner = -1; break; }
                owner = id;
            }
            if (owner >= 0) ++relation[owner].privateFlags;
        }
        active.forEachSetBit([&](int id) {
            const Cells neighbors = relation[id].contacts & active;
            const int degree = neighbors.popcount(), units = relation[id].bases.popcount();
            const int threshold = 2 + relation[id].privateFlags - units;
            if (threshold < 0 || degree > width || units > width) return;
            int adjacent[width], baseIds[width], n = 0, m = 0;
            neighbors.forEachSetBit([&](int center) { adjacent[n++] = center; });
            relation[id].bases.forEachSetBit([&](int unit) { baseIds[m++] = unit; });
            unsigned long long localContacts[width], localCoverage[width];
            for (int i = 0; i < degree; ++i) {
                const Center &other = relation[adjacent[i]];
                unsigned long long edges = 0, hits = 0;
                for (int j = 0; j < degree; ++j) edges |= ((unsigned long long)(other.contacts.test(adjacent[j]))) << j;
                for (int j = 0; j < units; ++j) hits |= ((unsigned long long)(other.bases.test(baseIds[j]))) << j;
                localContacts[i] = edges;
                localCoverage[i] = hits;
            }
            // 若只用单开替代仍不更贵，就无需保留该双击中心。
            IsolatedChords replacement{localContacts, localCoverage, threshold};
            if (!replacement.exceeds((1ULL << degree) - 1, 0, 0)) keep.reset(id);
        });
    }

    Cells reduce(const ClickGraph &graph) const {
        Workspace<Words> &workspace = ThrPDom().getWorkspace<Words>();
        Center (&relation)[Words * 64] = workspace.relation;
        const int centers = graph.candidates.size;
        std::fill_n(relation, centers, Center{});
        for (int id = 0; id < centers; ++id)
            for (int other : graph.neighbors[id]) relation[id].contacts.set(other);
        for (int i = 0; i < graph.zeroScopes.size(); ++i) {
            const span<const int> members = graph.zeroScopes[i];
            Cells joined;
            for (int id : members) joined.set(id);
            for (int id : members) relation[id].contacts |= joined;
        }
        for (int id = 0; id < centers; ++id) relation[id].contacts.reset(id);
        for (int i = 0; i < graph.baseClicks(); ++i)
            for (int id : graph.baseScope(i)) relation[id].bases.set(i);
        for (int i = 0; i < graph.mineScopes.size(); ++i)
            for (int id : graph.mineScopes[i]) relation[id].flags.set(i);

        // 基本点击和旗的编号在裁剪时不变，只需逐轮收缩候选邻域。
        Cells keep(centers);
        for (;;) {
            const Cells active = keep;
            active.forEachSetBit([&](int id) {
                const Center &from = relation[id];
                Cells alternatives = from.contacts & keep;
                while (alternatives.any()) {
                    const int next = alternatives.firstSetBit();
                    alternatives.reset(next);
                    const Center &to = relation[next];
                    if ((to.flags & ~from.flags).any() || (from.bases & ~to.bases).any()) continue;
                    Cells missing = active & from.contacts & ~to.contacts;
                    missing.reset(next);
                    if (!missing.any()) { keep.reset(id); break; }
                }
            });
            if (keep == active) removeSingles(graph, relation, active, keep);
            if (keep == active) return active;
        }
    }
};

// 为 16×16、40 雷的空盘选择双击扫描顺序。每个中心至多关联 8 组旗、9 组数字、
// 8 个零区和 9 个候选邻域，总组数不超过 40 + 216 + 216。
struct GreedyChordOrder {
    static constexpr int cells = 256, maxMembers = 34;
    int members[cells * maxMembers], incident[cells][maxMembers], degree[cells];
    int offset[2 * cells + 1], remaining[2 * cells], groups;

    struct GroupEnds { int factors, openings; };

    GroupEnds prepare(const thrp::dom::ClickGraph &graph, const thrp::Cells<4> &keep) {
        groups = 0;
        offset[0] = 0;
        std::fill_n(degree, graph.candidates.size, 0);
        auto group = [&](span<const int> scope, int owner) {
            int used = offset[groups];
            if (owner >= 0) members[used++] = owner;
            for (int id : scope) if (keep.test(id)) members[used++] = id;
            if (used - offset[groups] < 2) return;
            for (int i = offset[groups]; i < used; ++i) {
                const int id = members[i];
                incident[id][degree[id]++] = groups;
            }
            offset[++groups] = used;
        };
        for (const thrp::dom::ClickGraph::Scopes *scopes : {&graph.mineScopes, &graph.singleScopes})
            for (int i = 0; i < scopes->size(); ++i) group((*scopes)[i], -1);
        const int factors = groups;
        for (int i = 0; i < graph.zeroScopes.size(); ++i) group(graph.zeroScopes[i], -1);
        const int openings = groups;
        keep.forEachSetBit([&](int id) { group(graph.neighbors[id], id); });
        return {factors, openings};
    }

    void intervals(const GroupEnds &ends, const int *ranks, int *contacts, int *factors) const {
        for (int i = 0; i < ends.openings; ++i) {
            int first = ranks[members[offset[i]]], last = first;
            for (int j = offset[i] + 1; j < offset[i + 1]; ++j) {
                const int rank = ranks[members[j]];
                first = std::min(first, rank);
                last = std::max(last, rank);
            }
            int *delta = i < ends.factors ? factors : contacts;
            ++delta[first];
            --delta[last];
        }
        // 连续双击的邻域从中心处理后才开始活跃。
        for (int i = ends.openings; i < groups; ++i) {
            const int first = ranks[members[offset[i]]];
            int last = first;
            for (int j = offset[i] + 1; j < offset[i + 1]; ++j) last = std::max(last, ranks[members[j]]);
            ++contacts[first];
            --contacts[last];
        }
    }

    void choose(int count, const int *incumbent, bool reverse, int window, int *order) {
        int score[cells], available[cells];
        for (int i = 0; i < count; ++i) {
            const int id = incumbent[reverse ? count - 1 - i : i];
            available[i] = id;
            // 高位比较活跃组数的变化，低位按原顺序打破平手。
            score[id] = i;
        }
        for (int e = 0; e < groups; ++e) {
            remaining[e] = offset[e + 1] - offset[e];
            if (remaining[e] > 1)
                for (int k = offset[e]; k < offset[e + 1]; ++k) score[members[k]] += cells;
        }
        for (int i = 0; i < count; ++i) {
            int pick = i, minimum = score[available[i]];
            for (int j = i + 1, end = std::min(i + window, count); j < end; ++j) {
                const int candidateScore = score[available[j]];
                if (candidateScore >= minimum) continue;
                minimum = candidateScore;
                pick = j;
            }
            const int id = order[i] = available[pick];
            if (window == count) available[pick] = available[i];
            else std::copy_backward(available + i, available + pick, available + pick + 1);
            for (int k = 0; k < degree[id]; ++k) {
                const int e = incident[id][k], before = remaining[e]--;
                if (before <= 1) continue;
                const int size = offset[e + 1] - offset[e];
                // 组已引入或只剩一员时，下一次选中该组成员的代价各减一。
                const int drop = (before == size) + (before == 2);
                if (drop)
                    for (int j = offset[e]; j < offset[e + 1]; ++j) score[members[j]] -= drop * cells;
            }
        }
    }
};

template <int Words>
void ThrPDom::Reduction<Words>::order(const thrp::Board &board, const ClickGraph &graph, const Cells &keep, ClickGraph &output, bool tryGreedy) const {
    struct Width {
        int peakWithContacts, peak;
        unsigned long long work;
        std::strong_ordering operator<=>(const Width &) const = default;
    };

    Workspace<Words> &workspace = ThrPDom().getWorkspace<Words>();
    constexpr int capacity = Words * 64;
    vector<int> &positions = workspace.sweep.rank;
    vector<int> &contactDelta = workspace.sweep.contactDelta, &factorDelta = workspace.sweep.factorDelta;
    int (&order)[capacity] = workspace.sweep.order, (&best)[capacity] = workspace.sweep.best, (&byRank)[capacity] = workspace.sweep.byRank;
    int (&row)[capacity] = workspace.sweep.row, (&col)[capacity] = workspace.sweep.col;
    const int centers = keep.popcount();
    if (centers == 1) {
        best[0] = keep.firstSetBit();
        output.remap(graph, {best, centers}, positions);
        return;
    }
    positions.resize(graph.candidates.size);
    std::fill_n(positions.data, positions.size, -1);
    contactDelta.resize(centers);
    factorDelta.resize(centers);
    keep.forEachSetBit([&](int id) {
        row[id] = graph.candidates[id] / board.cols;
        col[id] = graph.candidates[id] % board.cols;
    });
    // 只沿线长合适的方向扫描，避免活跃的旗和数字因子超过一个字。
    const int width = std::max(64 / 3, std::min(board.rows, board.cols));
    const int first = board.rows <= width ? 0 : 2, end = board.cols <= width ? 4 : 2;
    Width minimum{};
    static thread_local GreedyChordOrder greedy;
    GreedyChordOrder::GroupEnds groups{};
    if constexpr (Words == 4) {
        if (tryGreedy) groups = greedy.prepare(graph, keep);
    }
    constexpr int windows[] = {5, 12, 16, 24};
    for (int direction = first; direction < end + (tryGreedy ? 6 : 0); ++direction) {
        if (direction >= end) {
            // 全局贪心后，在当前最优顺序上按多个窗口尝试局部调整。
            const int pass = direction - end;
            const int window = pass < 2 ? centers : std::min(centers, windows[pass - 2]);
            greedy.choose(centers, best, pass % 2 != 0, window, order);
            for (int i = 0; i < centers; ++i) positions[order[i]] = i;
        } else {
            std::fill_n(byRank, board.cells, -1);
            keep.forEachSetBit([&](int id) {
                const int y = direction == 3 ? board.rows - 1 - row[id] : row[id];
                const int x = direction == 1 ? board.cols - 1 - col[id] : col[id];
                byRank[direction < 2 ? x * board.rows + y : y * board.cols + x] = id;
            });
            for (int cell = 0, next = 0; cell < board.cells; ++cell) {
                const int id = byRank[cell];
                if (id < 0) continue;
                positions[id] = next;
                order[next++] = id;
            }
        }

        std::fill_n(contactDelta.data, centers, 0);
        std::fill_n(factorDelta.data, centers, 0);
        if (tryGreedy) greedy.intervals(groups, positions.data, contactDelta.data, factorDelta.data);
        else {
            for (int first = 0; first < centers; ++first) {
                const int id = order[first];
                int last = first;
                for (int next : graph.neighbors[id]) last = std::max(last, positions[next]);
                ++contactDelta[first];
                --contactDelta[last];
            }
            graph.zeroScopes.intervals(positions, contactDelta);
            graph.mineScopes.intervals(positions, factorDelta);
            graph.singleScopes.intervals(positions, factorDelta);
        }

        int contacts = 0, factors = 0, peakContacts = 0, peak = 0;
        unsigned long long work = 0;
        for (int i = 0; i + 1 < centers; ++i) {
            contacts += contactDelta[i];
            factors += factorDelta[i];
            const int active = contacts + factors;
            peakContacts = std::max(peakContacts, contacts);
            peak = std::max(peak, active);
            // 两项峰值只增不减。已经落后时，后面的区间无法让这一顺序胜出。
            if ((direction != first && peak + peakContacts > minimum.peakWithContacts) ||
                (direction >= end && peak > 40)) break;
            const unsigned long long cost = 1ULL << std::min(active, 60);
            work = std::min(work, std::numeric_limits<unsigned long long>::max() - cost) + cost;
        }
        // 每个中心最多引入 8 面旗和 9 个数字因子。
        if (direction >= end && peak > 40) continue;
        const Width score{peak + peakContacts, peak, work};
        if (direction == first || score < minimum) {
            minimum = score;
            std::copy_n(order, centers, best);
        }
    }
    output.remap(graph, {best, centers}, positions);
}

template <int Words>
ThrPDom::Result ThrPDom::minimum(const thrp::Board &board, const thrp::Cells<Words> &mines, const thrp::BoardState<Words> &boardState, int budget) {
    using Outcome = Result::Outcome;
    const int wrongFlags = (boardState.flags & ~mines).popcount();
    if (wrongFlags > budget) return {Outcome::Pruned, 0};
    budget -= wrongFlags;

    Workspace<Words> &workspace = getWorkspace<Words>();
    thrp::dom::ClickGraph &graph = workspace.graph, &ordered = workspace.ordered;
    int (&owners)[Words * 64] = workspace.build.owners, (&candidateId)[Words * 64] = workspace.build.candidateId;
    int (&stack)[Words * 64] = workspace.build.stack, (&scope)[Words * 64] = workspace.build.scope;
    const bool partial = GraphBuilder<Words>{board, mines, boardState}.build(graph, owners, candidateId, stack, scope);
    const Reduction<Words> reduction;
    if (!partial && board.mines <= Reduction<Words>::flagCapacity &&
        reduction.rejects(graph, mines, boardState.flags, owners, budget)) return {Outcome::Pruned, 0};

    const thrp::Cells<Words> keep = reduction.reduce(graph);
    if (!keep.any()) {
        const int remaining = graph.baseClicks() - graph.prepaidSeed;
        if (remaining > budget) return {Outcome::OverBudget, 0};
        return {Outcome::Found, remaining + wrongFlags};
    }
    const bool tryGreedy = Words == 4 && board.rows == 16 && board.cols == 16 && board.mines == 40 &&
                           !boardState.revealed.any() && !boardState.flags.any();
    reduction.order(board, graph, keep, ordered, tryGreedy);
    int singleCells[Words * 64];
    const bool boundedOpening = tryGreedy && budget < ordered.baseClicks();
    if (boundedOpening)
        for (int i = 0; i < ordered.singleScopes.size(); ++i) {
            const int owner = owners[ordered.zeroScopes.size() + i];
            singleCells[i] = owner < 0 ? -1 : graph.candidates[owner];
        }
    Result result = thrp::dom::FrontierSolver().minimum(ordered, budget, boundedOpening ? singleCells : nullptr);
    if (result.found()) result.clicks += wrongFlags;
    return result;
}

template ThrPDom::Result ThrPDom::minimum(const thrp::Board &, const thrp::Cells<2> &, const thrp::BoardState<2> &, int);
template ThrPDom::Result ThrPDom::minimum(const thrp::Board &, const thrp::Cells<4> &, const thrp::BoardState<4> &, int);
template ThrPDom::Result ThrPDom::minimum(const thrp::Board &, const thrp::Cells<8> &, const thrp::BoardState<8> &, int);

template <int Words> ThrPDom::Result ThrPDom::minimumClosed(const Grid<char> &layout, int budget) {
    const int rows = layout.rows(), cols = layout.cols();
    thrp::Cells<Words> mines;
    for (int cell = 0; cell < rows * cols; ++cell)
        if (layout[0][cell]) mines.set(cell);
    const thrp::Board board(rows, cols, mines.popcount());
    return minimum(board, mines, thrp::BoardState<Words>{}, budget);
}

ThrPDom::Result ThrPDom::minimum(const Grid<char> &mines, int budget) {
    const int cells = mines.rows() * mines.cols();
    if (cells <= 128) return minimumClosed<2>(mines, budget);
    if (cells <= 256) return minimumClosed<4>(mines, budget);
    return minimumClosed<8>(mines, budget);
}

} // 命名空间 mss
