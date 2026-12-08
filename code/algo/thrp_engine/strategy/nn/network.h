#pragma once

#include "algo/thrp_engine/strategy/nn/features.h"

#include <functional>

namespace mss::thrp {

struct Network {
    struct Weights {
        vector<float> values; // 由 load 展开，供连续多盘只读共享。
    };

    struct Candidate {
        Move move;
        float score; // 唯一存活招无需评分，此时为 NaN。
    };

    // 按分数降序返回相容候选，同分保留生成次序。requested 非空时只评分指定格号上的候选。
    bool rank(Position::State &position, Position::Pool &positions, const DynamicBitset &flags, int spent,
              const Position::ProbabilityResult &probability, const vector<int> &requested, const std::function<const Weights *()> &loadWeights,
              vector<Candidate> &ranked);

    // 读取 export_cpp.py 生成的小端权重。格式不符时返回 false。
    bool load(const unsigned char *bytes, int size, Weights &weights);
    // 根据同一盘面的特征按候选原序给出原始评分，包含两个评分头。
    void score(const Weights &weights, const NetworkFeatures::Input &input, const vector<Move> &moves, vector<float> &scores);

  private:
    struct Workspace;
    Workspace &getWorkspace();
};

} // 命名空间 mss::thrp
