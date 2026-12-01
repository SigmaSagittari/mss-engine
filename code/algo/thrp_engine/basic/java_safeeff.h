#pragma once

#include "core/datastructure/dynamic_bitset.h"
#include "game/position.h"

namespace mss {

// 复现 David Hill 的 SafeEFF 在有必安格时选择单开或双击的规则。
struct JavaSafeEff {
    using CellId = ObservedBoard::CellId;

    struct Move {
        enum class Kind { None, Open, Chord };
        Kind kind;
        CellId cell;
        unsigned char flags; // 按八邻域顺序保存本次补旗组合。
        Move() : kind(Kind::None), cell(-1), flags(0) {}
        Move(Kind kind, CellId cell, unsigned char flags = 0) : kind(kind), cell(cell), flags(flags) {}
    };

    // position、positions 与 probability 来自同一有解盘面；flags 是当前玩家实旗集合。
    // 输入借用至返回。盘面没有可开的确定安全格时返回空招。
    Move analyze(const Position::State &position, const Position::Pool &positions,
                     const Position::ProbabilityResult &probability, const DynamicBitset &flags);

  private:
    struct Chord;
    struct Workspace;
    Workspace &getWorkspace();
    void findChords(const ObservedBoard::Result &board, const DynamicBitset &flags, const vector<CellId> &witnesses, vector<Chord> &chords);
    void orderClears(const ObservedBoard::Result &marked, const Position::State &position, const Position::Pool &positions,
                     const Position::ProbabilityResult &probability, const DynamicBitset &flags,
                     const vector<CellId> &clears, vector<char> &nonzero, vector<CellId> &candidates);
    int secondGain(const ObservedBoard::Result &board, const DynamicBitset &flags, CellId first, CellId second, bool secondChordClick);
    Move score(const ObservedBoard::Result &board, const DynamicBitset &flags, const Position::State &counted,
               const Position::Pool &positions, const Position::ProbabilityResult &probability, CellId firstClear,
               const vector<Chord> &chords, const vector<char> &nonzero, const vector<CellId> &candidates);
    Move chord(const ObservedBoard::Result &board, const DynamicBitset &flags, CellId cell);
};

} // 命名空间 mss
