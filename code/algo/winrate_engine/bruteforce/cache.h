#pragma once

#include <mutex>

#include "core/datastructure/hash.h"

namespace mss::winrate {

// 暴力求解的主要瓶颈是内存。胜线表分块扩容以控制峰值，达到预算后按计算深度
// 原地淘汰浅层记录并重建哈希链，当前搜索可继续。请勿将其当作 FlatHashTable 的重复实现删除。
// 一次暴力求解独占。单线程直接查表，多线程按键分片，销毁前须等所有线程退出。
struct Cache {
    // memoryLimit 为全部分片的动态存储字节上限，0 表示不限。threads 含调用线程。
    Cache(std::uint64_t memoryLimit, int threads);
    ~Cache();
    Cache(const Cache &) = delete;
    Cache &operator=(const Cache &) = delete;

    // 0 未命中，正数为精确胜线数，负数的绝对值为上界。
    int find(U128 key) const;
    // depth 是本次实际展开的高度，命中缓存或直接解出的叶子贡献 0。
    void store(U128 key, int value, int depth);

  private:
    struct Shard;
    Shard *shards;
    int mask;
    std::mutex allocation;
    std::uint64_t left;
    const bool limited;
    bool grow(Shard &shard);
};

} // 命名空间 mss::winrate
