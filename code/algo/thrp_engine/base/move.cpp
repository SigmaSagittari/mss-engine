#include "algo/thrp_engine/base/move.h"

#include "core/algorithm/neighbors.h"
#include "core/assert.h"

namespace mss::thrp {

int Move::clicks(const Position::State &position) const {
    const probability::ObservedBoard::Result &board = position.board;
    const int rows = board.cells.rows(), cols = board.cells.cols();
    assert_(0 <= cell && cell < rows * cols, "操作格号越界");
    const bool revealed = probability::ObservedBoard().isNumber(board.cells[0][cell]);
    if (kind == Kind::Open) {
        assert_(!revealed, "单开目标格已揭开");
        return 1;
    }
    assert_(revealed, "双击中心必须是已揭数字");
    assert_((addFlags & removeFlags) == 0, "双击不可在同一格插旗和拔旗");

    const auto [row, col] = board.pos(cell);
    int count = 1, bit = 1;
    forEachAdjacent(row, col, rows, cols, [&](int y, int x) {
        const int near = board.id(y, x);
        const bool flagged = (addFlags & bit) || (!(removeFlags & bit) && position.flags.test(near));
        if (flagged && !position.usedFlags.test(near)) ++count;
        bit <<= 1;
    });
    return count;
}

bool Move::apply(Game &game) const {
    const probability::ObservedBoard::Result &board = game.position().board;
    const auto [row, col] = board.pos(cell);
    if (kind == Kind::Open) {
        if (game.flags().test(cell)) game.unflag(cell);
        return game.play(col, row) != -1;
    }
    auto adjust = [&](std::uint8_t mask, bool add) {
        if (!mask) return;
        int bit = 1;
        forEachAdjacent(row, col, board.cells.rows(), board.cells.cols(), [&](int y, int x) {
            if (mask & bit) {
                if (add)
                    game.flag(board.id(y, x));
                else
                    game.unflag(board.id(y, x));
            }
            bit <<= 1;
        });
    };
    adjust(removeFlags, false);
    adjust(addFlags, true);
    return game.chord(cell);
}

} // 命名空间 mss::thrp
