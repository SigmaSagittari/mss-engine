#include "algo/thrp_engine/effboard_finder/splitting/reservoir.h"

#include <algorithm>
#include <cmath>

namespace mss {

Reservoir::Reservoir(Count seed, int capacity)
    : random(seed, splitmix64(seed)), pairs(0), latest(0), current(-1), capacity(capacity), clock(0) {}

void Reservoir::removeLast() {
    const int family = heap[--heap.size].family;
    pairs -= 2ULL * --counts[family];
    if (!counts[family]) {
        freeSlots.push_back(family);
        if (family == current) current = -1;
    }
}

void Reservoir::resize(int limit) {
    capacity = limit;
    while (size() > limit) {
        std::pop_heap(heap.data, heap.data + heap.size);
        removeLast();
    }
}

void Reservoir::add(const Splitting<16>::Leaf &leaf, Count root, Count ordinal) {
    // 目标层深度固定。每次二分使相对权重翻倍，指数等待时间相应减半。
    const double priority = clock - std::ldexp(std::log1p(-random.nextUnit()), -leaf.binary);
    if (size() == capacity) {
        if (priority >= heap[0].priority) return;
        std::pop_heap(heap.data, heap.data + heap.size);
        removeLast();
    }
    if (root != latest || current < 0) {
        latest = root;
        if (freeSlots.size) current = freeSlots[--freeSlots.size];
        else {
            current = counts.size;
            counts.push_back(0);
        }
    }
    pairs += 2ULL * counts[current]++;
    heap.push_back({leaf.board.mines, root, ordinal, priority, current});
    std::push_heap(heap.data, heap.data + heap.size);
}

Reservoir::Entry Reservoir::take() {
    Entry *last = heap.data + heap.size;
    std::iter_swap(std::min_element(heap.data, last), last - 1);
    const Entry result = last[-1];
    removeLast();
    std::make_heap(heap.data, last - 1);
    clock = result.priority;
    return result;
}

double Reservoir::rate() const {
    return size() < 2 ? 0 : 100. * pairs / size() / (size() - 1);
}

bool Reservoir::ready(double limit) const {
    return size() == capacity || (size() >= 10 && rate() <= limit);
}

} // 命名空间 mss
