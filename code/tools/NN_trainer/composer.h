#pragma once

#include "policy.h"

namespace mss::nn_trainer {

// 构造和持久化合成策略。配置、模型路径或 JSON 读写无效时报告错误并终止。
// 配置检查采用 CompositePolicy 的参数范围，模型张量契约由推理底座检查。
struct Composer {
    // 保留传入的全部策略字段。相对模型路径从当前工作目录解析，返回可读文件的绝对路径。
    CompositePolicy compose(const SingleNet &net, const CombineParams &strategy);
    CompositePolicy compose(const SingleNet &nn1, const SingleNet &nn2, const CombineParams &strategy);

    // JSON 提供 strategy、nn1、nn2。单网的 nn2 为 null，双网的 nn2 为路径字符串。
    // strategy 含 d4。双网须提供 alpha、tau，单网省略 alpha、tau 时分别取 1、0。
    // 相对模型路径从 JSON 目录解析，返回可读文件的绝对路径。
    CompositePolicy read(const std::filesystem::path &file);

    // 将策略写入 file，可替换已有的策略 JSON。file 相对于当前工作目录，须与模型文件不同。
    // 写入绝对模型路径。单网的 alpha、tau 若无法用有限 JSON 数字表示，则省略对应的无效字段。
    // 同一 file 的写入由调用者串行，读者须等写入完成。
    void write(const CompositePolicy &policy, const std::filesystem::path &file);
};

} // 命名空间 mss::nn_trainer
