#pragma once

#include "parallel_game_runner.h"

namespace mss::nn_trainer {

// 蒸馏算子的原生采集阶段。外层入口负责临时目录生命周期和随后执行文件训练。
struct Distiller {
    struct Config {
        ParallelGameRunner::Config runner;
        int samplesPerGame;

        Config(const ParallelGameRunner::Config &runner, int samplesPerGame)
            : runner(runner), samplesPerGame(samplesPerGame) {}
    };

    // 两组盘数为正，用独立新盘采集训练与验证样本。每局从策略决策里随机保留至多 samplesPerGame 个。
    // samplesPerGame 为正，有评分的决策不足时全部保留。sampleDir 由调用方独占。
    // 成功返回后 train.bin 和 validation.bin 才可交给 Python 读取。
    void collect(const Policy &teacher, int trainingGames, int validationGames, const std::filesystem::path &sampleDir, const Config &config);

  private:
    struct Workspace;
    Workspace &getWorkspace();
};

} // 命名空间 mss::nn_trainer
