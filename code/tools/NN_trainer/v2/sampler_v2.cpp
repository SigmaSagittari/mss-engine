#include <bit>
#include <cmath>
#include <cstring>

#include "tools/NN_trainer/common/collector.h"
#include "network.h"

namespace mss::nn_trainer {

struct PolicyV2 {
    static constexpr bool batched = true;
    static constexpr int maxBatchWork = Network::maxArms;

    struct Worker {
        Teacher teacher;
        Teacher::Timing timing;
    };

    struct Pending {
        Teacher::NetworkInput input;
        Frame frame;
        std::vector<float> logits;
    };

    PolicyV2() : cache("build/trt-cache"), backend("cuda"), device(0), tau(2.0), fp16(false), env(nullptr) {}

    bool flag(std::string_view name) {
        if (name != "--fp16") return false;
        fp16 = true;
        return true;
    }

    bool option(std::string_view name, std::string_view value) {
        if (name == "--model") model = value;
        else if (name == "--trt-cache") cache = value;
        else if (name == "--backend") backend = value;
        else if (name == "--tau") {
            const std::from_chars_result parsed = std::from_chars(value.data(), value.data() + value.size(), tau);
            require(parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size() && std::isfinite(tau) && tau >= 0,
                    "tau 应为有限非负数");
        } else if (name == "--device") {
            require(value == "cuda" || value.starts_with("cuda:"), "device 应为 cuda:N");
            device = value == "cuda" ? 0 : integer<int>(value.substr(5));
        } else return false;
        return true;
    }

    void help() {
        std::cout << "[--model FILE] [--fp16] [--backend cuda|trt] [--trt-cache DIR] [--device cuda:N] [--batch-size N] [--tau N]\n";
    }

    void start(int batchSize) {
        require(device >= 0 && (backend == "cuda" || backend == "trt"), "backend 或 CUDA 编号无效");
        if (model.empty()) {
            model = "frozen/W48-B2.split.fp16.onnx";
            fp16 = true;
        }
        env = Ort::Env(ORT_LOGGING_LEVEL_ERROR, "sampler_v2");
        network = std::make_unique<Network>(env, model, Network::Config{device, batchSize, backend, cache, fp16});
        frames.reserve(batchSize);
    }

    void signature(U128Hasher &hash) {
        hash.mix(2, std::bit_cast<unsigned long long>(tau), fp16);
        hash.mixBytes(backend.data(), backend.size());
        mixFile(hash, model);
    }

    Decision decideFast(Worker &worker, Game &game, int paid, bool main, Pending &pending) {
        const Teacher::Check check = main ? Teacher::Check::Exact : Teacher::Check::Deferred;
        const Teacher::Decision decision = worker.teacher.choose(game.position(), game.positions(), game.flags(),
                                                                  paid, pending.input, worker.timing, check, main);
        if (decision.layer != Teacher::Layer::NN) return Solved{decision.move, false};
        pending.frame.build(pending.input, paid);
        return NeedBatch{(int)pending.frame.arms.size()};
    }

    int batchMultiple() const { return backend == "trt" ? 16 : 1; }

    BatchTiming evaluateBatch(span<Pending *const> batch) {
        frames.clear();
        for (const Pending *pending : batch) frames.push_back(&pending->frame);
        network->runFrames({frames.data(), (int)frames.size()}, logits);
        int offset = 0;
        for (Pending *pending : batch) {
            const int count = pending->frame.arms.size();
            pending->logits.assign(logits.data() + offset, logits.data() + offset + count);
            offset += count;
        }
        return {network->totalSeconds, network->packedSeconds, network->inferenceSeconds, network->rebound};
    }

    thrp::Move finishBatch(Worker &worker, Game &game, bool, Pending &pending) {
        const int selected = worker.teacher.select(game.position(), game.positions(), pending.input,
                                                    {pending.logits.data(), (int)pending.logits.size()}, tau);
        return pending.input.actions[selected];
    }

    void prepareRoot(Worker &, Game &, const Pending &pending, Sample &sample) {
        const Frame &frame = pending.frame;
        const int count = frame.arms.size();
        sample.arms.clear();
        sample.arms.reserve(count);
        sample.extra.resize((24 * cells + 14 * count) * sizeof(float));
        std::memcpy(sample.extra.data(), frame.planes.data(), frame.planes.size() * sizeof(float));
        unsigned char *scalars = sample.extra.data() + 24 * cells * sizeof(float);
        for (int i = 0; i < count; ++i) {
            const Arm &arm = frame.arms[i];
            sample.arms.push_back({pending.input.actions[i], arm.reveal, pending.input.alive[i] != 0});
            std::memcpy(scalars + 14 * i * sizeof(float), arm.scalars, sizeof(arm.scalars));
        }
    }

    void writeExtra(Worker &worker, Sample &sample, Position::State &position, Position::Pool &positions, const DynamicBitset &flags) {
        worker.teacher.writeExtra(sample, position, positions, flags);
    }

  private:
    fs::path model, cache;
    std::string backend;
    int device;
    double tau;
    bool fp16;
    Ort::Env env;
    std::unique_ptr<Network> network;
    std::vector<const Frame *> frames;
    std::vector<float> logits;
};

} // 命名空间 mss::nn_trainer

int main(int argc, char **argv) {
    return mss::nn_trainer::Collector<mss::nn_trainer::PolicyV2>().run(argc, argv);
}

