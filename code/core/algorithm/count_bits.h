#pragma once

#include <bit>
#include <cstdint>

namespace mss {

struct CountBits {
    constexpr int operator()(std::uint64_t word) const {
#if defined(__POPCNT__) || defined(__aarch64__) || defined(__wasm__)
        return std::popcount(word);
#else
        // 通用 x86-64 构建没有 POPCNT，避免每个字都调用编译器的运行库函数。
        word -= (word >> 1) & UINT64_C(0x5555555555555555);
        word = (word & UINT64_C(0x3333333333333333)) + ((word >> 2) & UINT64_C(0x3333333333333333));
        word = (word + (word >> 4)) & UINT64_C(0x0f0f0f0f0f0f0f0f);
        return (word * UINT64_C(0x0101010101010101)) >> 56;
#endif
    }
};

} // 命名空间 mss
