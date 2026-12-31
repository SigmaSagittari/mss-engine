#pragma once

#include "algo/thrp_engine/strategy/network/network_type.h"
#include "game/position.h"

namespace mss::thrp {

struct NetworkPrepare {
    struct Result {
        // Empty 表示按当前筛选条件无候选（safeOnly 时即全盘无必安招）。
        enum class Status { Empty, Unique, Ready, Cancelled };

        Status status;
        NetworkType::Input input;

        Result() : status(Status::Empty) {}
        void clear();
    };

    // probability 来自本局面和本池。safeOnly 只保留必安招。
    // 全盘唯一招保留在 input.moves[0]，不生成特征。只有 Ready 才有完整特征。
    void prepare(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                 bool safeOnly, Result &result);

  private:
    struct Workspace;
    Workspace &getWorkspace();
};

} // 命名空间 mss::thrp
