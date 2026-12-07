#pragma once

#include "policy.h"
#include "algo/thrp_engine/move.h"
#include "core/datastructure/vector.h"

namespace mss::nn_trainer {

struct InferReservoir {
    struct Config {
        enum class Backend { Cuda, TensorRT };

        Backend backend;
        int device; // 非负 CUDA 设备编号。
        int batchSize; // 单批最多推理的盘面数。
        int maxPending; // 待打包盘面上限。
        std::filesystem::path trtCache; // TensorRT 模式的引擎缓存目录。

        Config(Backend backend, int device, int batchSize, int maxPending, const std::filesystem::path &trtCache)
            : backend(backend), device(device), batchSize(batchSize), maxPending(maxPending), trtCache(trtCache) {}
    };

    struct Input {
        struct Features {
            float scalars[9];
            unsigned char revealMask; // 位序与招法格的 Board::Neighbors 一致。
        };

        // 危险：复用时不先清零。提交前须写满 20 个平面及所有有效特征字段。
        float planes[20][16][16];
        vector<Features> features; // 与提交的单开和双击候选同序。
        // 精确的 0/1 存活标记，双网启用 tau 加分时与候选等长同序。单网推理可留空。
        vector<unsigned char> alive;
    };

    // 拥有一个策略的模型及共享推理缓冲。构造时读取策略和配置，之后调用方可释放这两个输入。
    struct Pool {
        Pool(const Policy &policy, const Config &config);
        Pool(const Pool &) = delete;
        Pool &operator=(const Pool &) = delete;
        ~Pool();

      private:
        friend struct InferReservoir;
        struct State;
        State *state;
    };

    // 多个生产线程可提交。候批队列满时等待可用容量，接收线程独立运行，不足整批也可推进。
    // tag 由调用方指定，在已提交且未收取的任务间唯一。
    // 提交返回后即可复用 candidates 和 input。收取相同 tag 前，logits 独供推理底座访问且须保持地址稳定。
    // 候选分数保持输入顺序。攒批时优先取较小的 priority，同优先级按提交顺序处理。
    void submit(Pool &pool, int tag, const vector<thrp::Move> &candidates, const Input &input, vector<float> &logits, unsigned long long priority = 0);
    // 单个接收线程等待并收取一个结果，同时交回 logits。分数数量与该任务的候选数量一致。
    // close 后收完全部结果才返回 false。
    bool receive(Pool &pool, int &tag);
    // 确认所有生产线程此后都不会提交时调用一次。收完结果并结束各调用线程后销毁 pool。
    void close(Pool &pool);

  private:
    struct Workspace;
    Workspace &getWorkspace();
};

} // 命名空间 mss::nn_trainer
