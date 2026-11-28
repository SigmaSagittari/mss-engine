#pragma once

#include "core/datastructure/dynamic_bitset.h"
#include "game/position.h"

namespace mss {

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

    // 复现 David Hill 的 EFFICIENCY 在有必安单开时选择单开或双击的规则。
    // position、positions 与 probability 来自同一有解盘面；flags 是当前玩家实旗集合。
    // 不修改输入盘面与局面池。盘面没有可开的确定安全格时返回空招。
    Move analyze(const Position::Result &position, const Position::Pool &positions,
                     const Position::ProbabilityResult &probability, const DynamicBitset &flags);

  private:
    struct Chord;
    struct Workspace;
    Workspace &getWorkspace();
    void findChords(const ObservedBoard::Result &board, const DynamicBitset &flags, const vector<CellId> &witnesses, vector<Chord> &chords);
    void orderClears(const ObservedBoard::Result &marked, const Position::Result &position, const Position::Pool &positions,
                     const Position::ProbabilityResult &probability, const DynamicBitset &flags,
                     const vector<CellId> &clears, vector<char> &nonzero, vector<CellId> &candidates);
    Move score(const ObservedBoard::Result &board, const DynamicBitset &flags, const Position::Result &counted,
                   const Position::Pool &positions, const Position::ProbabilityResult &probability, CellId firstClear,
                   const vector<Chord> &chords, const vector<char> &nonzero, const vector<CellId> &candidates);
    int secondGain(const ObservedBoard::Result &board, const DynamicBitset &flags, CellId first, CellId second, bool secondChordClick);
    Move chord(const ObservedBoard::Result &board, const DynamicBitset &flags, CellId cell);
};

} // 命名空间 mss
