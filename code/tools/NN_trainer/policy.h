#pragma once

#include "core/datastructure/optional.h"

#include <filesystem>
#include <variant>

namespace mss::nn_trainer {

// C++ 部署侧的单网。单网可传 CPU 的 w64.f32 或 GPU 的分头 ONNX 路径，配套的 .pt 由 Python 训练入口单独接收。
// 使用 Trainer 和 Distiller 导出的 SplitNoJava 张量契约。
// image 为 20 个 16×16 平面，scalars 为每招 9 个标量，board 和 cell 为每招的批内盘号和盘内格号。
// opens 和 chords 是候选下标，add 和 reveal 是双击掩码。两路输出依次为 open_logits 和 chord_logits。
struct SingleNet {
    // 相对路径以接收它的操作开始时的工作目录为基准。
    std::filesystem::path onnx;

    SingleNet(const std::filesystem::path &onnx) : onnx(onnx) {}
};

struct CombineParams {
    float alpha;
    float tau;
    bool d4;

    CombineParams(float alpha, float tau, bool d4) : alpha(alpha), tau(tau), d4(d4) {}
};

// 低频策略配置，可直接组装提交。运行前由推理底座校验生效参数、打开模型并校验张量契约。
// d4 决定各模型是否先对齐八折预测并取均值。nn2 为空时使用 nn1 分数。
// 双网计算 alpha * nn1 + (1 - alpha) * nn2，再给 nn2 评分最高的存活招加 tau。
// nn2 最高分并列时，增量只加给原候选顺序的第一招。
// 双网要求 alpha 在 [0, 1] 内且 tau 有限非负。单网忽略两项。
struct CompositePolicy {
    CombineParams strategy;
    SingleNet nn1;
    mss::optional<SingleNet> nn2;
};

using Policy = std::variant<SingleNet, CompositePolicy>;

} // 命名空间 mss::nn_trainer
