#pragma once

#include "algo/thrp_engine/effboard_finder/splitting/splitting.h"
#include "core/algorithm/rng.h"

namespace mss {

// 同一棵树的候选连续送入。随机优先级越小越先抽取，大顶堆淘汰最大值。
struct Reservoir {
    using Count = unsigned long long;
    struct Entry {
        Splitting<16>::Mask mines;
        Count root, ordinal;
        double priority;
        int family;
        bool operator<(const Entry &other) const { return priority < other.priority; }
    };

    Reservoir(Count seed, int capacity);
    void resize(int capacity);
    void add(const Splitting<16>::Leaf &leaf, Count root, Count ordinal);
    Entry take();
    int size() const { return heap.size; }
    double rate() const;
    bool ready(double limit) const;

  private:
    vector<Entry> heap;
    vector<int> counts, freeSlots;
    Random random;
    Count pairs, latest;
    int current, capacity;
    double clock;
    void removeLast();
};

} // 命名空间 mss
