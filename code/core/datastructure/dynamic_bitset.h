#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>

#include "core/assert.h"
#include "core/datastructure/bit_mask.h"
#include "core/datastructure/vector.h"

namespace mss {

// 运行期位集合。resize 保留重叠范围，缩小时清除越界位，扩展出的位均为零。
class DynamicBitset {
  public:
    DynamicBitset() : size_(0) {}

    int size() const { return size_; }
    int wordCount() const { return (int)words_.size; }
    // index 必须在 [0, wordCount()) 内，末字未使用的高位均为 0。
    std::uint64_t word(int index) const { return words_[index]; }

    bool operator==(const DynamicBitset &other) const {
        if (size_ != other.size_) return false;
        for (int i = 0; i < words_.size; ++i)
            if (words_[i] != other.words_[i]) return false;
        return true;
    }

    void swap(DynamicBitset &other) {
        words_.swap(other.words_);
        std::swap(size_, other.size_);
    }

    void resize(int size) {
        const int words = size / 64 + (size % 64 != 0);
        const int previous = (int)words_.size;
        words_.resize(words);
        for (int i = previous; i < words; ++i) words_.data[i] = 0;
        const bool shrinking = size < size_;
        size_ = size;
        if (shrinking && size % 64) words_.data[words - 1] &= tailMask();
    }

    // 全部置零，保留位数和存储。
    void clear() {
        for (int i = 0; i < words_.size; ++i) words_[i] = 0;
    }

    // 把可见范围内的位全部置 1，并清除尾部 padding 位。
    void setAll() {
        for (int i = 0; i < words_.size; ++i) words_.data[i] = ~std::uint64_t{};
        if (size_ % 64 != 0) words_.data[words_.size - 1] &= tailMask();
    }

    // index 必须小于当前 size；热路径依赖此契约，不做边界检查。
    void reset(int index) { words_.data[index / 64] &= ~(std::uint64_t{1} << (index % 64)); }
    void set(int index) { words_.data[index / 64] |= std::uint64_t{1} << (index % 64); }
    bool test(int index) const { return ((words_.data[index / 64] >> (index % 64)) & 1) != 0; }

    bool any() const {
        for (int i = 0; i < words_.size; ++i)
            if (words_[i] != 0) return true;
        return false;
    }

    // 调用方保证至少有一位置位。
    int firstSetBit() const {
        int i = 0;
        while (i < words_.size && words_[i] == 0) ++i;
        assert_(i < words_.size, "DynamicBitset::firstSetBit 要求位集非空");
        return i * 64 + std::countr_zero(words_[i]);
    }

    // 以下二元操作要求两侧位数相同。
    DynamicBitset &operator&=(const DynamicBitset &other) {
        for (int i = 0; i < words_.size; ++i) words_[i] &= other.words_[i];
        return *this;
    }

    DynamicBitset &operator|=(const DynamicBitset &other) {
        for (int i = 0; i < words_.size; ++i) words_[i] |= other.words_[i];
        return *this;
    }

    DynamicBitset &andNot(const DynamicBitset &other) {
        for (int i = 0; i < words_.size; ++i) words_[i] &= ~other.words_[i];
        return *this;
    }

    bool intersects(const DynamicBitset &other) const {
        for (int i = 0; i < words_.size; ++i)
            if ((words_[i] & other.words_[i]) != 0) return true;
        return false;
    }

    int popcount() const {
        int count = 0;
        for (int i = 0; i < words_.size; ++i) count += CountBits()(words_[i]);
        return count;
    }

    // 按递增下标访问所有置位位；遍历期间不要改动同一个 bitset。
    template <typename Callback> void forEachSetBit(Callback &&callback) const {
        for (int wordIndex = 0; wordIndex < (int)words_.size; ++wordIndex) {
            std::uint64_t word = words_.data[wordIndex];
            while (word != 0) {
                const std::uint64_t lowbit = word & (~word + std::uint64_t{1});
                callback(wordIndex * 64 + std::countr_zero(lowbit));
                word ^= lowbit;
            }
        }
    }

  private:
    std::uint64_t tailMask() const {
        const int tail = size_ % 64;
        return tail == 0 ? ~std::uint64_t{} : (std::uint64_t{1} << tail) - 1;
    }

    vector<std::uint64_t> words_;
    int size_;
};

} // 命名空间 mss
