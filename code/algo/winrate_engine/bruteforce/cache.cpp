#include "algo/winrate_engine/bruteforce/cache.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <new>

#include "core/datastructure/vector.h"

namespace mss::winrate {

struct Cache::Shard {
    struct Node {
        U128 key;
        int value;
        std::uint32_t next;
    };

    enum : std::uint32_t { blockBits = 16, blockSize = 1u << blockBits };

    template <typename T> struct Blocks {
        T *first;
        vector<T *> extra;
        std::uint64_t capacity;

        Blocks() : first(nullptr), capacity(0) {}
        ~Blocks() {
            ::operator delete(first);
            for (int i = 0; i < extra.size; ++i) ::operator delete(extra[i]);
        }
        T *block(std::uint32_t id) { return id < blockSize ? first : extra[(id >> blockBits) - 1]; }
        T &operator[](std::uint32_t id) { return block(id)[id & (blockSize - 1)]; }

        // 危险：新槽未初始化。桶由 rebuild 写入，节点和深度只读取 size 以内的记录。
        bool reserve(std::uint64_t count, std::uint64_t &left, bool depth = false) {
            while (capacity < count) {
                const int index = capacity >> blockBits;
                const std::uint64_t length = std::min<std::uint64_t>(count, blockSize);
                const std::uint64_t bytes = (sizeof(T) + depth) * length;
                if (bytes > left) return false;
                left -= bytes;
                if (index && !extra.push_back(nullptr, left)) {
                    left += bytes;
                    return false;
                }
                T *next = (T *)::operator new(bytes);
                if (capacity && capacity < blockSize) {
                    std::memcpy(next, first, sizeof(T) * capacity);
                    if (depth) std::memcpy(next + length, first + capacity, capacity);
                    ::operator delete(first);
                    left += (sizeof(T) + depth) * capacity;
                }
                if (index) extra[index - 1] = next;
                else first = next;
                capacity = (std::uint64_t)index * blockSize + length;
            }
            return true;
        }
    };

    std::mutex mutex;
    Blocks<Node> nodes;
    Blocks<std::uint32_t> heads;
    // 限额模式把深度字节紧接在同块节点之后，增长时一起搬迁。
    unsigned char &storedDepth(std::uint32_t id) {
        Node *end = nodes.block(id) + std::min<std::uint64_t>(nodes.capacity, blockSize);
        return ((unsigned char *)end)[id & (blockSize - 1)];
    }

    std::uint32_t size, mask;
    int minDepth;

    Shard() : size(0), mask(0), minDepth(1) {}

    std::uint32_t locate(U128 key) {
        if (!size) return UINT32_MAX;
        std::uint32_t id = heads[U128Hash()(key) & mask];
        while (id != UINT32_MAX && nodes[id].key != key) id = nodes[id].next;
        return id;
    }

    void rebuild() {
        const std::uint64_t count = mask + 1ULL;
        for (std::uint64_t i = 0; i < count; i += blockSize)
            std::fill_n(heads.block(i), std::min<std::uint64_t>(blockSize, count - i), UINT32_MAX);
        for (std::uint32_t i = 0; i < size; ++i) {
            Node &node = nodes[i];
            std::uint32_t &head = heads[U128Hash()(node.key) & mask];
            node.next = head;
            head = i;
        }
    }

    void compact() {
        // 跳过不会淘汰任何记录的门槛。深度仅影响留存，不参与胜线判定。
        int lowest = 255;
        for (std::uint32_t i = 0; i < size; ++i) lowest = std::min(lowest, (int)storedDepth(i));
        minDepth = lowest + 1;
        std::uint32_t kept = 0;
        for (std::uint32_t i = 0; i < size; ++i) {
            if (storedDepth(i) < minDepth) continue;
            nodes[kept] = nodes[i];
            storedDepth(kept++) = storedDepth(i);
        }
        size = kept;
        rebuild();
    }
};

Cache::Cache(std::uint64_t memoryLimit, int threads)
    : shards(nullptr), mask(threads > 1 ? 255 : 0), left(memoryLimit ? memoryLimit : UINT64_MAX), limited(memoryLimit != 0) {
    if (!mask) return;
    const std::uint64_t bytes = sizeof(Shard) * (mask + 1);
    if (left < bytes) return;
    left -= bytes;
    // 显式申请，避免数组 new 的额外长度字段超出预算。
    shards = new (::operator new(bytes)) Shard[mask + 1];
}

Cache::~Cache() {
    if (shards) std::destroy_n(shards, mask + 1);
    ::operator delete(shards);
}

int Cache::find(U128 key) const {
    if (!shards) return 0;
    Shard &shard = shards[key.lo & mask];
    std::unique_lock<std::mutex> lock(shard.mutex, std::defer_lock);
    if (mask) lock.lock();
    const std::uint32_t id = shard.locate(key);
    return id == UINT32_MAX ? 0 : shard.nodes[id].value;
}

bool Cache::grow(Shard &shard) {
    const std::uint32_t size = shard.size;
    const std::uint64_t count = !size ? 256 : size > shard.mask ? 2ULL * size : shard.mask + 1ULL;
    const std::uint64_t next = size < Shard::blockSize ? std::max(256u, size * 2) : size + 1ULL;
    bool ok;
    {
        // 仅扩容时共享额度。目录、数据块和扩容时尚未释放的旧块都占用预算。
        std::unique_lock<std::mutex> lock(allocation, std::defer_lock);
        if (mask) lock.lock();
        ok = size < UINT32_MAX && shard.heads.reserve(count, left) &&
            shard.nodes.reserve(next, left, limited);
    }
    if (!ok) {
        if (!size || !limited) {
            shard.minDepth = 256;
            return false;
        }
        shard.compact();
    } else if (!size || size > shard.mask) {
        shard.mask = count - 1;
        shard.rebuild();
    }
    return true;
}

void Cache::store(U128 key, int value, int depth) {
    if (!shards) {
        if (mask || left < sizeof(Shard)) return;
        left -= sizeof(Shard);
        shards = new (::operator new(sizeof(Shard))) Shard;
    }
    Shard &shard = shards[key.lo & mask];
    std::unique_lock<std::mutex> lock(shard.mutex, std::defer_lock);
    if (mask) lock.lock();
    depth = std::min(depth, 255);
    const std::uint32_t id = shard.locate(key);
    if (id != UINT32_MAX) {
        int &old = shard.nodes[id].value;
        if (value > 0 || (old < 0 && value > old)) {
            old = value;
            if (limited && depth > shard.storedDepth(id)) shard.storedDepth(id) = depth;
        }
        return;
    }
    if (depth < shard.minDepth) return;
    if (shard.size == shard.nodes.capacity || shard.size > shard.mask || shard.size == UINT32_MAX) {
        if (!grow(shard) || depth < shard.minDepth) return;
    }
    std::uint32_t &head = shard.heads[U128Hash()(key) & shard.mask];
    shard.nodes[shard.size] = {key, value, head};
    if (limited) shard.storedDepth(shard.size) = depth;
    head = shard.size++;
}

} // 命名空间 mss::winrate
