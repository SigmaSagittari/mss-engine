#pragma once

#include "infer_reservoir.h"

namespace mss::nn_trainer {

struct Sampler {
    struct Config {
        InferReservoir::Config inference;
        int workers;

        Config(const InferReservoir::Config &inference, int workers)
            : inference(inference), workers(workers) {}
    };

    // workers 为正数。
    // 按目录累计目标采集。目录已有足够样本时直接返回，新增分片接续编号且返回前写毕。
    // outputDirectory 由本次采样独占，正式分片为 THRPNN1。
    void sample(const SingleNet &net, const std::filesystem::path &outputDirectory, unsigned long long targetSamples, const Config &config);

  private:
    struct Run;
    struct Workspace;
    Workspace &getWorkspace();
};

} // 命名空间 mss::nn_trainer
