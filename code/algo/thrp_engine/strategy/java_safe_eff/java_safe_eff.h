#pragma once

#include "algo/zini_engine/base/move.h"
#include "algo/winrate_engine/winrate.h"
#include "game/position.h"

namespace mss::thrp {

struct JavaSafeEff {
    struct Config {
        WinRate::Config winRate;
    };

    struct Result {
        enum class Source { SafeEff, WinRate };

        Source source;
        zini::Move move;
    };

    // 有必安时自行选择效率招。仅无必安时调用 WinRate，此时最多得到一个单开格。
    // 有推荐时覆写 result，返回 true。
    bool analyze(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                 const Config &config, Result &result);

  private:
    struct Workspace;
    Workspace &getWorkspace();
};

} // 命名空间 mss::thrp
