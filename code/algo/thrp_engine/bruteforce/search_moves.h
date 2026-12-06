#pragma once

#include "algo/thrp_engine/board.h"
#include "algo/thrp_engine/move.h"
#include "core/datastructure/span.h"
#include "core/datastructure/vector_pool.h"

namespace mss::thrp {

// 生成策略搜索的招法，并在单张或一组雷图上推演同一招。
struct SearchMoves {
    enum class Stage {
        Root, // 网页可执行的独立单开、拔旗和双击。
        Continuation // 可合并单开与双击，并在观测可区分雷图时推迟双击。
    };

    struct Step {
        Move::Kind kind;
        std::uint8_t addFlags, removeFlags;
        // 仅续步双击可先单开中心。中心须在所有剩余雷图上是同一非零数字。
        bool openBeforeChord;
        int cell;

        Step() : Step(Move::Kind::None, -1) {}
        Step(Move::Kind kind, int cell, std::uint8_t addFlags = 0, std::uint8_t removeFlags = 0, bool openBeforeChord = false)
            : kind(kind), addFlags(addFlags), removeFlags(removeFlags), openBeforeChord(openBeforeChord), cell(cell) {}
        Step(const Move &move) : Step(move.kind, move.cell, move.addFlags, move.removeFlags) {}
        bool operator==(const Step &) const = default;

        // 根部直接返回此动作。合招在执行双击前还需单开中心一击。
        Move move() const { return {kind, cell, addFlags, removeFlags}; }
        int clicks() const { return move().clicks() + openBeforeChord; }
    };

    // 策略搜索准备一次，按同一盘面的行优先格号读取。
    template <int Words> struct KnownLayout {
        Cells<Words> mines;
        Cells<Words> zeros; // 已揭和未揭的全部零格。
        // 危险：assign 只写盘内格，省去尾部初始化。安全格存邻雷数，雷格使用内部编码。
        std::uint8_t digits[Words * 64];

        // mineCells 按 geometry 的盘面格号置位，盘外位为零。覆写本雷图。
        void assign(const Board::Geometry<Words> &geometry, const Cells<Words> &mineCells);

        // 只有该格在两张图上都安全时，数字差异才可用于区分雷图。
        bool digitsDifferOnSafeCell(const KnownLayout &other, int cell) const {
            const int digit = digits[cell], otherDigit = other.digits[cell];
            return digit != otherDigit && digit != mineDigit && otherDigit != mineDigit;
        }

        bool hasPositiveDigit(int cell) const {
            const int digit = digits[cell];
            return digit > 0 && digit < mineDigit;
        }

      private:
        enum { mineDigit = 9 };
    };

    template <int Words> struct Result {
        struct Group {
            Cells<Words> revealed; // 执行该招后的全部已揭格，含原先已揭及零区展开。
            vectorPool<int>::vector layouts; // 来自 Result::layouts，覆写结果或截断该段后失效。
        };

        vector<Group> groups; // 成功执行该招的观测分组。
        vectorPool<int> layouts; // 各组的输入雷图下标，由本结果持有。
        int directReveals; // 单开或双击直接揭开的安全格数，零区展开不计。
        Cells<Words> flags; // 执行该招后的全部旗位，各组相同。
    };

    // 按揭格及数字分组，组内保留输入 ID 顺序。
    // 无成功分组时 groups 为空，直接揭格数为 0。
    template <int Words>
    void group(const Board::Geometry<Words> &geometry, const BoardState<Words> &boardState, const vector<KnownLayout<Words>> &boards,
              span<const int> layouts, const Step &move, Result<Words> &result);
    // layouts 是符合当前观测的非空雷图 ID 序列，影响同分招法先后。覆写 moves。
    template <int Words>
    void generate(const Board::Geometry<Words> &geometry, const BoardState<Words> &boardState, const vector<KnownLayout<Words>> &boards,
                  const vector<int> &layouts, Stage stage, vector<Step> &moves);

  private:
    template <int Words> struct Workspace;
    template <int Words> Workspace<Words> &getWorkspace();
    template <int Words> struct Target;
    template <int Words> struct Generation;
    template <int Words> struct Partition;
};

} // 命名空间 mss::thrp
