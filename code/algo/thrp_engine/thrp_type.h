#pragma once

#include <cstdint>
#include <type_traits>

#include "core/datastructure/bit_mask.h"
#include "core/datastructure/hash.h"
#include "core/datastructure/span.h"

namespace mss {

// 各 ThrP 后端共用行优先格号、盘面几何、观测状态及招法。
struct ThrPBoard {
    static constexpr int maxCells = 512;

    struct Neighbors {
        int cells[8];
        int count;

        // 借用当前邻域表，重建或销毁该表后失效。
        span<const int> items() const { return {cells, count}; }
    };

    int rows, cols, mines, cells;
    const Neighbors *neighbors;

    // storage 借用到求解完成。rebuild 为 false 时，须已填好同尺寸的邻域表。
    ThrPBoard(int rows, int cols, int mines, Neighbors *storage, bool rebuild = true);
};

template <int Words> using ThrPCells = bitMask<Words>;

template <int Words> struct ThrPGeometry {
    const ThrPBoard &board;
    const ThrPCells<Words> *adjacent;

    // storage 与 board.neighbors 同序，借用到求解完成。
    ThrPGeometry(const ThrPBoard &board, ThrPCells<Words> *storage);

    // cell 和 flags 使用当前盘面的格号，返回按原邻域顺序编码的旗位掩码。
    std::uint8_t neighborFlags(int cell, const ThrPCells<Words> &flags) const {
        const ThrPBoard::Neighbors &nearby = board.neighbors[cell];
        unsigned mask = 0;
        for (int i = 0; i < nearby.count; ++i) mask |= flags.test(nearby.cells[i]) << i;
        return mask;
    }
};

template <int Words> struct ThrPView {
    ThrPCells<Words> revealed;
    ThrPCells<Words> flags;

    bool operator==(const ThrPView &) const = default;

    U128 hash() const {
        std::uint64_t shown = revealed.word(0) ^ (revealed.word(1) * 0x9e3779b97f4a7c15ULL);
        std::uint64_t marked = flags.word(0) ^ (flags.word(1) * 0xd1b54a32d192ed03ULL);
        if constexpr (Words >= 4) {
            shown ^= (revealed.word(2) * 0xbf58476d1ce4e5b9ULL) ^ (revealed.word(3) * 0x94d049bb133111ebULL);
            marked ^= (flags.word(2) * 0x94d049bb133111ebULL) ^ (flags.word(3) * 0xbf58476d1ce4e5b9ULL);
        }
        for (int word = 4; word < Words; ++word) {
            shown = splitmix64(shown ^ revealed.word(word));
            marked = splitmix64(marked ^ flags.word(word));
        }
        return {shown, marked};
    }
};

struct ThrPMove {
    enum class Kind : std::uint8_t {
        None, Open, Unflag, Chord,
        // 仅用于非根策略搜索。单开在剩余雷图中必安全且为同一非零数字的未揭格，紧接着双击该格。
        // 根节点不会返回此招。
        OpenAndChord
    };

    Kind kind;
    // 双击按八邻域顺序保存补旗和撤旗；独立拔旗使用 cell。
    std::uint8_t addFlags, removeFlags;
    int cell; // 空招时无格号。

    ThrPMove() : ThrPMove(Kind::None, -1) {}
    ThrPMove(Kind kind, int cell, std::uint8_t addFlags = 0, std::uint8_t removeFlags = 0)
        : kind(kind), addFlags(addFlags), removeFlags(removeFlags), cell(cell) {}
    bool operator==(const ThrPMove &) const = default;
};

template <int Words> struct ThrPLayout {
    ThrPCells<Words> mines;
    std::uint16_t threeBV;
    std::uint16_t remaining;
};

// 同步调用借用回调函数；函数对象须活到本次调用返回。
template <typename T> struct ThrPObserver {
    ThrPObserver() : callback(nullptr), context(nullptr) {}
    template <typename F> requires (!std::is_same_v<F, ThrPObserver>)
    ThrPObserver(F &function) : callback([](void *self, const T &value) { (*(F *)self)(value); }), context(&function) {}
    ThrPObserver(const ThrPObserver &) = default;
    void operator()(const T &value) const { if (callback) callback(context, value); }

  private:
    void (*callback)(void *, const T &);
    void *context;
};

} // 命名空间 mss
