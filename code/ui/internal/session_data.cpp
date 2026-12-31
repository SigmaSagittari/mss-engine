#include "ui/internal/session_data.h"

namespace mss::ui {

void SessionData::Search::reset() {
    position.reset();
    pool.clear();
}

void SessionData::Analysis::invalidate(bool observation, bool candidatesChanged) {
    exact.clear();
    thr.reset();
    thrResult = {};
    if (observation || candidatesChanged) {
        anytime.clear();
        win.reset();
        winResult = {};
    }
    if (observation) {
        riskPool.clear();
        probability.reset();
    }
}

} // 命名空间 mss::ui
