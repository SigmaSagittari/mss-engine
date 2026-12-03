#pragma once

#include "algo/winrate_engine/winrate.h"

namespace mss::UI {

// UI 持有搜索参数。
struct Config {
    Position::Config position;
    WinRate::Config winRate;
    long long searchNodeLimit;

    Config(bool parallel);
};

// UI 唯一公开入口；本地服务和计算会话由该函数持有。
void run(bool openBrowser);

}
