#include "algo/probability_engine/observed_board/observed_board.h"

namespace mss::probability {

void ObservedBoard::Pool::clear() {
    changes.data.clear();
}

void ObservedBoard::applyDelta(Result &result, const Delta &delta, const Pool &pool, bool reverse) {
    // Grid 按行连续存储，首行指针加格号即可定位。
    if (reverse) {
        for (const Delta::Change &change : pool.changes.reverseSpan(delta.changes))
            result.cells[0][change.cell] = change.previous;
    } else
        for (const Delta::Change &change : pool.changes.span(delta.changes))
            result.cells[0][change.cell] = change.next;
}

} // 命名空间 mss::probability
