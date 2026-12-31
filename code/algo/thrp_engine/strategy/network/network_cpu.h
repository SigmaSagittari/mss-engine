#pragma once

#include "algo/thrp_engine/strategy/network/network_type.h"

namespace mss::thrp {

struct NetworkCpu {
    // model 已加载，input 有完整特征。lambda 为 0 时由模型估计，否则取 [0.15, 1.20] 内的指定值。
    // 原地覆写 result，取消时清空分数并标记 cancelled。
    void infer(const NetworkType::Model &model, const NetworkType::Input &input, float lambda, NetworkType::Prediction &result);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    float silu(float x);
    void dense(const float *w, const float *input, int count, int outputs, float *out);
};

} // 命名空间 mss::thrp
