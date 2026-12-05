#pragma once

#include <array>
#include <chrono>
#include <deque>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include <onnxruntime_cxx_api.h>

#include "tools/NN_trainer/common/game_runner.h"
#include "core/datastructure/span.h"
#include "teacher.h"

namespace mss::nn_trainer {

struct Arm {
    unsigned short cell;
    unsigned char add, reveal;
    float scalars[10];
};

struct Frame {
    std::array<float, 20 * cells> planes;
    std::vector<Arm> arms;
    int chordCount;

    // 危险：送入推理前，build 覆写全部特征平面。
    Frame() : chordCount(0) {}
    void build(const Teacher::NetworkInput &input, int paid);
};

struct Network {
    static constexpr int maxArms = 75000;

    struct Config {
        int device, batchSize;
        std::string_view backend;
        std::filesystem::path trtCache;
        bool fp16;
    };

    const std::string backend;
    double packedSeconds, inferenceSeconds, totalSeconds;
    long long rebound;

    Network(Ort::Env &env, const std::filesystem::path &model, const Config &config);
    void runFrames(span<const Frame *const> frames, std::vector<float> &values);

private:
    struct TransferBuffer {
        unsigned char *host, *device;
        std::size_t capacity;

        TransferBuffer() : host(nullptr), device(nullptr), capacity(0) {}
        ~TransferBuffer();
        void release();
        void reserve(std::size_t bytes);
        void upload(std::size_t bytes);
        void download(std::size_t bytes);
    };

    struct Tensor {
        std::array<std::int64_t, 4> shape;
        std::size_t length, offset, bytes;
        ONNXTensorElementDataType type;

        Tensor();
        Tensor(ONNXTensorElementDataType type, std::initializer_list<std::int64_t> dimensions, std::size_t &end);
        Ort::Value view(const Ort::MemoryInfo &memory, unsigned char *data, int rank) const;
    };

    struct Shape {
        int boards, arms, opens, chords;
        bool operator==(const Shape &) const = default;
    };

    struct Plan {
        Shape shape;
        Ort::IoBinding binding;
        std::array<Tensor, 8> inputs;
        std::array<Tensor, 2> outputs;
        std::size_t inputBytes, outputBytes;

        Plan(Shape shape, Ort::Session &session);
    };

    int device;
    bool half, split;
    Ort::MemoryInfo gpu;
    Ort::Session session;
    TransferBuffer input, output;
    std::deque<Plan> plans;
    ONNXTensorElementDataType logitsTypes[2];

    ONNXTensorElementDataType outputType(std::string_view name) const;
    Plan &prepare(Shape shape);
    Shape shapeFor(int positions, int candidates, int opens, int chords) const;
    template <typename T> T *pinned(const Tensor &tensor) const;
    template <typename Precision> void packFrames(const Plan &plan, mss::span<const Frame *const> frames);
    void execute(Plan &plan, int arms, int opens, int chords, std::vector<float> &values, std::chrono::steady_clock::time_point begin);
    void unpack(const Tensor &tensor, mss::span<const std::int64_t> indices, std::vector<float> &values);
};

} // 命名空间 mss::nn_trainer
