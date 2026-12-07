#pragma once

#include "parallel_game_runner.h"

#include <string>

namespace mss::nn_trainer {

struct Evaluator {
    // 盘源可为新盘配置，或 --replay-from 指定的新版报告文件。
    // 回放按记录顺序重打所有真实 gameSeed。
    using Games = std::variant<ParallelGameRunner::FreshGames, std::filesystem::path>;
    // 自持的 JSON 文本。单策略与配对报告共用 statistics 和 games 字段。
    // games 各项含用 32 个十六进制字符表示的 128 位 gameSeed 与 scores 数组。
    // statistics 和 scores 按传入策略顺序排列。
    using EvalReport = std::string;

    // 跑完全部新盘或回放盘后生成报告。调用期间保持策略、盘源和运行配置不变。
    // 双策略重载为每盘分别运行两个策略，按同盘对齐成绩。
    EvalReport evaluate(const Policy &policy, const Games &games, const ParallelGameRunner::Config &config);
    EvalReport evaluate(const Policy &first, const Policy &second, const Games &games, const ParallelGameRunner::Config &config);

  private:
    EvalReport evaluatePolicies(const Policy &first, const Policy *second, const Games &games, const ParallelGameRunner::Config &config);
    struct Workspace;
    Workspace &getWorkspace();
};

} // 命名空间 mss::nn_trainer
