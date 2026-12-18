#pragma once

#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <type_traits>
#include <utility>

#include "core/assert.h"
#include "core/compiler.h"

namespace mss {

// 极简动态数组：只分配、扩容和记录长度，不构造也不析构元素。
// 危险：resize 增大的区域不初始化，读取前必须写入；元素类型必须可平凡复制。
// 元素可平凡复制在使用处断言，允许 T 内含 vectorPool<T>::vector 的自引用切片。
template <typename T> struct vector {
    T *data;
    mss::size_t size;
    mss::size_t capacity;

    vector() : data(nullptr), size(0), capacity(0) {}
    // 深拷贝 other 的内容；容量够用时不重新分配。
    vector(const vector &other) : data(nullptr), size(0), capacity(0) { *this = other; }
    vector &operator=(const vector &other) {
        if (this == &other) return *this;
        resize(other.size);
        if (other.size > 0) std::memcpy(data, other.data, sizeof(T) * other.size);
        return *this;
    }
    ~vector() { ::operator delete(data); }

    T &operator[](mss::size_t index) { return data[index]; }
    const T &operator[](mss::size_t index) const { return data[index]; }
    std::uint64_t allocatedBytes() const { return (std::uint64_t)capacity * sizeof(T); }

    std::uint64_t release() {
        const std::uint64_t bytes = allocatedBytes();
        ::operator delete(data);
        data = nullptr;
        size = capacity = 0;
        return bytes;
    }

    // 交换存储所有权，不分配或复制元素。
    void swap(vector &other) {
        std::swap(data, other.data);
        std::swap(size, other.size);
        std::swap(capacity, other.capacity);
    }

    // 清空元素，保留已分配的存储。
    void clear() { size = 0; }

    // 容量不足时至少按两倍扩容并保留已有元素；缩小只改长度，不释放存储。
    void resize(mss::size_t count) {
        static_assert(std::is_trivially_copyable_v<T>, "vector 的元素类型必须可平凡复制");
        if (count > capacity) reallocate(resizeCapacity(count));
        size = count;
    }

    // 额度须包含扩容期间同时存在的旧、新缓冲；成功后只保留新缓冲的开销。
    bool resize(mss::size_t count, std::uint64_t &memoryLeft) {
        static_assert(std::is_trivially_copyable_v<T>, "vector 的元素类型必须可平凡复制");
        if (count > capacity && !reallocate(resizeCapacity(count), memoryLeft)) return false;
        size = count;
        return true;
    }

    // 按值传参：调用方传入本容器元素时，扩容释放旧存储前已完成拷贝。
    void push_back(T value) {
        static_assert(std::is_trivially_copyable_v<T>, "vector 的元素类型必须可平凡复制");
        if (size == capacity) reallocate(appendCapacity());
        data[size++] = value;
    }

    bool push_back(T value, std::uint64_t &memoryLeft) {
        static_assert(std::is_trivially_copyable_v<T>, "vector 的元素类型必须可平凡复制");
        if (size == capacity && !reallocate(appendCapacity(), memoryLeft)) return false;
        data[size++] = value;
        return true;
    }

  private:
    // 仅扩容时检查元素数和字节数。最后一次增长允许小于两倍。
    constexpr mss::size_t maxCount() const { return (std::numeric_limits<mss::size_t>::max)() / sizeof(T); }

    mss::size_t resizeCapacity(mss::size_t count) const {
        assert_(count <= maxCount(), "数组长度超过可寻址范围");
        if (capacity > maxCount() / 2) return maxCount();
        return count > capacity * 2 ? count : capacity * 2;
    }

    mss::size_t appendCapacity() const {
        assert_(capacity < maxCount(), "数组已达到可寻址上限");
        return capacity == 0 ? 4 : resizeCapacity(capacity + 1);
    }

    bool reallocate(mss::size_t newCapacity, std::uint64_t &memoryLeft) {
        const std::uint64_t bytes = (std::uint64_t)newCapacity * sizeof(T);
        if (bytes > memoryLeft) return false;
        memoryLeft -= bytes - allocatedBytes();
        reallocate(newCapacity);
        return true;
    }

    void reallocate(mss::size_t newCapacity) {
        T *next = (T *)::operator new(sizeof(T) * newCapacity);
        if (size > 0) std::memcpy(next, data, sizeof(T) * size);
        ::operator delete(data);
        data = next;
        capacity = newCapacity;
    }
};

// 只用于进程级 Table。每个实例固定带 32 个原子指针槽，严禁用作普通局部或临时容器。
//
// 单写者、多读者。capacity、reserve 和 push_back 由外部 Table 持锁串行调用。
// 读者通过 size() 或所属 Table 的发布状态确认下标已写入，再无锁读取。
// [0, size()) 内已发布元素的引用在容器析构前一直有效。
// 析构前须结束所有读写。
template <typename T> struct extendableVector {
    static_assert(std::is_trivially_copyable_v<T>);
    static_assert(std::atomic<T *>::is_always_lock_free);
    static_assert(std::atomic<mss::size_t>::is_always_lock_free);

    extendableVector() : chunks{}, size_(0), capacity_(0) {}
    extendableVector(const extendableVector &) = delete;
    extendableVector &operator=(const extendableVector &) = delete;

    ~extendableVector() {
        for (const std::atomic<T *> &chunk : chunks) {
            T *data = chunk.load(std::memory_order_relaxed);
            if constexpr (alignof(T) > __STDCPP_DEFAULT_NEW_ALIGNMENT__)
                ::operator delete(data, std::align_val_t{alignof(T)});
            else
                ::operator delete(data);
        }
    }

    mss::size_t size() const { return size_.load(std::memory_order_acquire); }
    mss::size_t capacity() const { return capacity_; }

    const T &operator[](mss::size_t index) const {
        // 第 b 块有 2^b 个元素，从下标 2^b - 1 起。
        const std::uint32_t key = index + 1;
        const int block = std::bit_width(key) - 1;
        return chunks[block].load(std::memory_order_acquire)[key - (mss::size_t{1} << block)];
    }

    // 前置条件：count 不超过 2^32 - 1，所需分块的字节数可用 mss::size_t 表示。
    // 危险：预留的分块不初始化元素。push_back 写入槽位后才发布新增长度。
    void reserve(mss::size_t count) {
        while (capacity_ < count) {
            const mss::size_t length = capacity_ + 1;
            T *data;
            if constexpr (alignof(T) > __STDCPP_DEFAULT_NEW_ALIGNMENT__)
                data = (T *)::operator new(length * sizeof(T), std::align_val_t{alignof(T)});
            else
                data = (T *)::operator new(length * sizeof(T));
            chunks[std::bit_width((std::uint32_t)length) - 1].store(data, std::memory_order_release);
            capacity_ += length;
        }
    }

    // 前置条件：追加后元素总数不超过 2^32 - 1，所需分块的字节数可用 mss::size_t 表示。
    void push_back(T value) {
        const mss::size_t index = size_.load(std::memory_order_relaxed);
        if (index == capacity_) reserve(index + 1);
        const std::uint32_t key = index + 1;
        const int block = std::bit_width(key) - 1;
        T *const slot = chunks[block].load(std::memory_order_relaxed) + (key - (mss::size_t{1} << block));
        std::memcpy(slot, &value, sizeof(T));
        size_.store(key, std::memory_order_release);
    }

  private:
    std::atomic<T *> chunks[32];
    std::atomic<mss::size_t> size_;
    mss::size_t capacity_;
};

} // 命名空间 mss
