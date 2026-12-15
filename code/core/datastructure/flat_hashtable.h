#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>

#include "core/assert.h"
#include "core/compiler.h"
#include "core/datastructure/hash.h"

namespace mss {

// 开放寻址、线性探测；容量为 2 的幂，负载不超过 1/2。
// 清空保留存储，下次在另一端建表，扩容时优先复用不重叠的区间。
template <typename Key, typename Value, typename Hash = SplitMix64Hash> class FlatHashTable {
    struct Slot {
        // 危险：空槽的 key/value 不初始化；只读 used，插入填完 key/value 后才标记占用。
        Key key;
        Value value;
        unsigned char used;
    };

  public:
    static constexpr int loadDivisor = 2;

    FlatHashTable() : hash_(), slots_(nullptr), activeSlots_(nullptr), allocated_(0), capacity_(0), size_(0) {}
    FlatHashTable(const FlatHashTable &other) : FlatHashTable() { *this = other; }
    ~FlatHashTable() { delete[] slots_; }

    FlatHashTable &operator=(const FlatHashTable &other) {
        if (this == &other) return *this;
        if (allocated_ < other.capacity_) {
            Slot *slots = new Slot[other.capacity_];
            delete[] slots_;
            slots_ = slots;
            allocated_ = other.capacity_;
        }
        hash_ = other.hash_;
        activeSlots_ = slots_;
        capacity_ = other.capacity_;
        size_ = other.size_;
        for (mss::size_t i = 0; i < capacity_; ++i) {
            activeSlots_[i].used = other.activeSlots_[i].used;
            if (activeSlots_[i].used) {
                activeSlots_[i].key = other.activeSlots_[i].key;
                activeSlots_[i].value = other.activeSlots_[i].value;
            }
        }
        return *this;
    }

    mss::size_t size() const { return size_; }
    bool empty() const { return size_ == 0; }
    std::uint64_t allocatedBytes() const { return (std::uint64_t)allocated_ * sizeof(Slot); }
    void clear() { capacity_ = size_ = 0; }

    // 释放全部槽位并返回释放的字节数，供调用方归还内存预算。
    std::uint64_t release() {
        const std::uint64_t bytes = allocatedBytes();
        delete[] slots_;
        slots_ = activeSlots_ = nullptr;
        allocated_ = capacity_ = size_ = 0;
        return bytes;
    }

    void reserve(mss::size_t expected) {
        assert_(expected <= maxSlots / loadDivisor, "哈希表预留槽位超过可寻址范围");
        mss::size_t need = 1;
        while (need < expected * loadDivisor) need <<= 1;
        if (need > capacity_) rehash(need);
    }

    Value *find(const Key &key) {
        const mss::size_t index = findIndex(key);
        return index == capacity_ ? nullptr : &activeSlots_[index].value;
    }

    const Value *find(const Key &key) const {
        const mss::size_t index = findIndex(key);
        return index == capacity_ ? nullptr : &activeSlots_[index].value;
    }

    Value &operator[](const Key &key) {
        Slot &slot = insertionSlot(key);
        if (!slot.used) { slot.key = key; slot.value = Value{}; slot.used = 1; ++size_; }
        return slot.value;
    }

    void emplace(const Key &key, const Value &value) {
        Slot &slot = insertionSlot(key);
        if (!slot.used) { slot.key = key; slot.value = value; slot.used = 1; ++size_; }
    }

    // 内存不足时保持原表；扩容时先为新表预留整块空间。
    bool emplace(const Key &key, const Value &value, std::uint64_t &memoryLeft) {
        if (!reserveForInsert(key, memoryLeft)) return false;
        emplace(key, value);
        return true;
    }

    Value *getOrInsert(const Key &key, std::uint64_t &memoryLeft) {
        return reserveForInsert(key, memoryLeft) ? &(*this)[key] : nullptr;
    }

  private:
    mss::size_t findIndex(const Key &key) const {
        if (size_ == 0) return capacity_;
        mss::size_t index = hash_(key) & (capacity_ - 1);
        while (activeSlots_[index].used) {
            if (activeSlots_[index].key == key) return index;
            index = (index + 1) & (capacity_ - 1);
        }
        return capacity_;
    }

    Slot &insertionSlot(const Key &key) {
        if (size_ >= capacity_ / loadDivisor) {
            const mss::size_t index = findIndex(key);
            if (index != capacity_) return activeSlots_[index];
            rehash(insertCapacity());
        }
        mss::size_t index = hash_(key) & (capacity_ - 1);
        while (activeSlots_[index].used && !(activeSlots_[index].key == key)) index = (index + 1) & (capacity_ - 1);
        return activeSlots_[index];
    }

    static constexpr mss::size_t maxSlots = (std::numeric_limits<mss::size_t>::max)() / sizeof(Slot);

    mss::size_t insertCapacity() const {
        assert_(capacity_ <= maxSlots / 2, "哈希表扩容超过可寻址范围");
        return capacity_ ? capacity_ * 2 : 4;
    }

    bool reserveForInsert(const Key &key, std::uint64_t &memoryLeft) {
        if (size_ < capacity_ / loadDivisor || findIndex(key) != capacity_) return true;
        const mss::size_t next = insertCapacity();
        if (capacity_ + next > allocated_) {
            const std::uint64_t bytes = ((std::uint64_t)capacity_ + next) * sizeof(Slot);
            if (bytes > memoryLeft) return false;
            memoryLeft -= bytes - allocatedBytes();
        }
        rehash(next);
        return true;
    }

    void rehash(mss::size_t newCapacity) {
        assert_(newCapacity <= maxSlots - capacity_, "哈希表新旧槽位总数超过可寻址范围");
        const bool allocate = capacity_ + newCapacity > allocated_;
        // 留够新旧两张表的空间，清空后重建到相同规模时继续复用双端区间。
        Slot *next = allocate ? new Slot[capacity_ + newCapacity] : (activeSlots_ == slots_ ? slots_ + allocated_ - newCapacity : slots_);
        for (mss::size_t i = 0; i < newCapacity; ++i) next[i].used = 0;
        for (mss::size_t i = 0; i < capacity_; ++i) {
            const Slot &source = activeSlots_[i];
            if (!source.used) continue;
            mss::size_t index = hash_(source.key) & (newCapacity - 1);
            while (next[index].used) index = (index + 1) & (newCapacity - 1);
            next[index].key = source.key;
            next[index].value = source.value;
            next[index].used = 1;
        }
        if (allocate) {
            delete[] slots_;
            slots_ = next;
            allocated_ = capacity_ + newCapacity;
        }
        activeSlots_ = next;
        capacity_ = newCapacity;
    }

    Hash hash_;
    Slot *slots_;
    Slot *activeSlots_;
    mss::size_t allocated_;
    mss::size_t capacity_;
    mss::size_t size_;
};

} // 命名空间 mss
