#include "network.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <immintrin.h>
#include <memory>
#include <type_traits>

extern "C" {
int cudaSetDevice(int);
int cudaMalloc(void **, std::size_t);
int cudaFree(void *);
int cudaHostAlloc(void **, std::size_t, unsigned int);
int cudaFreeHost(void *);
int cudaMemcpy(void *, const void *, std::size_t, int);
const char *cudaGetErrorString(int);
}

namespace mss::nn_trainer {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;
void Frame::build(const Teacher::NetworkInput &in, int paid) {
    std::fill_n(planes.data(), 11 * cells, 0.f);
    for (int i = 0; i < cells; ++i) {
        if (in.view[i] < 11) planes[in.view[i] * cells + i] = 1;
        planes[11 * cells + i] = in.frontier[i];
        planes[12 * cells + i] = (float)in.probability[i];
        planes[13 * cells + i] = in.safe[i] && in.view[i] == 9;
        planes[14 * cells + i] = in.mine[i];
        planes[15 * cells + i] = in.logSurvival[i];
    }
    const float global[]{(float)(paid / 216.0), (float)(in.remaining / 216.0),
                         (float)(in.unknownMines / 40.0), (float)(in.flags / 40.0)};
    for (int i = 0; i < 4; ++i) std::fill_n(planes.data() + (16 + i) * cells, cells, global[i]);
    arms.resize(in.actions.size);
    chordCount = 0;
    for (int i = 0; i < (int)arms.size(); ++i) {
        const thrp::Move &move = in.actions[i];
        const bool chord = move.kind == thrp::Move::Kind::Chord;
        const Teacher::NetworkInput::Features &f = in.features[i];
        chordCount += chord;
        arms[i] = {(unsigned short)move.cell, move.addFlags, f.revealMask,
                   {(float)chord, (float)f.clicks, (float)f.revealCount, (float)f.certainSafe,
                    (float)f.javaSafeEff, f.openSurvival, f.addedMineSum, f.addedMineMin,
                    f.revealedMineSum, f.revealedMineMax}};
    }
}

constexpr std::array<std::array<unsigned char, 8>, 256> bitsByMask = [] {
    std::array<std::array<unsigned char, 8>, 256> table{};
    for (int mask = 0; mask < 256; ++mask)
        for (int bit = 0; bit < 8; ++bit) table[mask][bit] = (mask >> bit) & 1;
    return table;
}();

void cudaCheck(int code) {
    if (code) throw std::runtime_error(cudaGetErrorString(code));
}

Network::TransferBuffer::~TransferBuffer() { release(); }

void Network::TransferBuffer::release() {
    if (device) cudaFree(device);
    if (host) cudaFreeHost(host);
    host = device = nullptr;
    capacity = 0;
}

void Network::TransferBuffer::reserve(std::size_t bytes) {
    if (bytes <= capacity) return;
    release();
    const std::size_t size = std::bit_ceil(bytes);
    void *pin = nullptr, *gpu = nullptr;
    cudaCheck(cudaHostAlloc(&pin, size, 0));
    host = (unsigned char *)pin;
    cudaCheck(cudaMalloc(&gpu, size));
    device = (unsigned char *)gpu;
    capacity = size;
}

void Network::TransferBuffer::upload(std::size_t bytes) { cudaCheck(cudaMemcpy(device, host, bytes, 1)); }
void Network::TransferBuffer::download(std::size_t bytes) { cudaCheck(cudaMemcpy(host, device, bytes, 2)); }

__attribute__((target("avx,f16c")))
void convertHalf(const float *source, unsigned short *target, std::size_t count) {
    std::size_t i = 0;
    for (; i + 8 <= count; i += 8) {
        const __m128i values = _mm256_cvtps_ph(_mm256_loadu_ps(source + i), _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);
        std::memcpy(target + i, &values, sizeof(values));
    }
    for (; i < count; ++i) target[i] = _cvtss_sh(source[i], _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC);
}

Network::Tensor::Tensor() : shape{}, length(1), offset(0), bytes(0), type{} {}

Network::Tensor::Tensor(ONNXTensorElementDataType type, std::initializer_list<std::int64_t> dimensions, std::size_t &end)
    : Tensor() {
    this->type = type;
    std::copy(dimensions.begin(), dimensions.end(), shape.begin());
    for (std::int64_t dim : dimensions) length *= (std::size_t)dim;
    const int element = type == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ? 4 :
                        type == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16 ? 2 :
                        type == ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64 ? 8 : 1;
    offset = (end + 255) & ~(std::size_t)255;
    bytes = length * element;
    end = offset + bytes;
}

Ort::Value Network::Tensor::view(const Ort::MemoryInfo &memory, unsigned char *data, int rank) const {
    return Ort::Value::CreateTensor(memory, data + offset, bytes, shape.data(), rank, type);
}

Network::Plan::Plan(Shape shape, Ort::Session &session)
    : shape(shape), binding(session), inputBytes(0), outputBytes(0) {}

Network::Network(Ort::Env &env, const fs::path &model, const Config &config)
    : backend(config.backend), packedSeconds(0), inferenceSeconds(0), totalSeconds(0), rebound(0),
      device(config.device), gpu("Cuda", OrtDeviceAllocator, device, OrtMemTypeDefault), session(nullptr) {
    const OrtApi &api = Ort::GetApi();
    Ort::SessionOptions options;
    options.SetIntraOpNumThreads(1);
    options.SetInterOpNumThreads(1);
    options.SetGraphOptimizationLevel(ORT_ENABLE_ALL);
    const std::string deviceId = std::to_string(device);
    if (backend == "trt") {
        fs::create_directories(config.trtCache);
        const std::string cache = config.trtCache.string();
        // 稀疏 B 模型的形状契约。未来自定义模型可继续用 CUDA EP。
        const auto shape = [](int b, int a, int o, int c) {
            const std::string B = std::to_string(b), A = std::to_string(a), O = std::to_string(o), C = std::to_string(c);
            return "image:" + B + "x20x16x16,board:" + A + ",cell:" + A + ",scalars:" + A + "x10,add:" + C +
                   "x8,reveal:" + C + "x8,opens:" + O + ",chords:" + C;
        };
        const int optimal = std::min(128, config.batchSize);
        const std::string min = shape(1, 1, 1, 1), opt = shape(optimal, optimal * 24000 / 128, optimal * 11000 / 128, optimal * 13000 / 128),
                          max = shape(config.batchSize, maxArms, maxArms, maxArms);
        OrtTensorRTProviderOptionsV2 *ptr;
        Ort::ThrowOnError(api.CreateTensorRTProviderOptions(&ptr));
        std::unique_ptr<OrtTensorRTProviderOptionsV2, decltype(api.ReleaseTensorRTProviderOptions)> trt(ptr, api.ReleaseTensorRTProviderOptions);
        const char *keys[]{"device_id", "trt_fp16_enable", "trt_engine_cache_enable", "trt_engine_cache_path",
                           "trt_profile_min_shapes", "trt_profile_opt_shapes", "trt_profile_max_shapes", "trt_builder_optimization_level"};
        const char *values[]{deviceId.c_str(), "1", "1", cache.c_str(), min.c_str(), opt.c_str(), max.c_str(), "3"};
        Ort::ThrowOnError(api.UpdateTensorRTProviderOptions(trt.get(), keys, values, std::size(keys)));
        options.AppendExecutionProvider_TensorRT_V2(*trt);
    }
    OrtCUDAProviderOptionsV2 *raw;
    Ort::ThrowOnError(api.CreateCUDAProviderOptions(&raw));
    std::unique_ptr<OrtCUDAProviderOptionsV2, decltype(api.ReleaseCUDAProviderOptions)> cuda(raw, api.ReleaseCUDAProviderOptions);
    const char *keys[]{"device_id", "use_tf32", "cudnn_conv_algo_search", "fuse_conv_bias"};
    const char *values[]{deviceId.c_str(), config.fp16 ? "1" : "0", "HEURISTIC", "0"};
    Ort::ThrowOnError(api.UpdateCUDAProviderOptions(cuda.get(), keys, values, std::size(keys)));
    options.AppendExecutionProvider_CUDA_V2(*cuda);
    session = Ort::Session(env, model.c_str(), options);

    Ort::AllocatorWithDefaultOptions allocator;
    const char *names[]{"image", "board", "cell", "scalars", "add", "reveal", "opens", "chords"};
    const std::size_t count = session.GetInputCount();
    require(count == 6 || count == 8, "ONNX 应有 6 个稠密输入或 8 个分头输入");
    split = count == 8;
    for (std::size_t i = 0; i < count; ++i) {
        const Ort::AllocatedStringPtr name = session.GetInputNameAllocated(i, allocator);
        require(std::string_view(name.get()) == names[i], "ONNX 输入名或顺序与约定不符");
    }
    const Ort::TypeInfo imageType = session.GetInputTypeInfo(0), scalarType = session.GetInputTypeInfo(3);
    const Ort::ConstTensorTypeAndShapeInfo info = imageType.GetTensorTypeAndShapeInfo();
    const Ort::ConstTensorTypeAndShapeInfo armInfo = scalarType.GetTensorTypeAndShapeInfo();
    const std::vector<std::int64_t> imageShape = info.GetShape(), scalarShape = armInfo.GetShape();
    require(imageShape.size() == 4 && imageShape[2] == 16 && imageShape[3] == 16 && scalarShape.size() == 2,
            "ONNX 局面或候选张量维数有误");
    require(imageShape[1] == 20 && scalarShape[1] == 10, "v2 模型须使用 20 通道和 10 个逐招标量");
    half = info.GetElementType() == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16;
    require((half || info.GetElementType() == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) &&
            info.GetElementType() == armInfo.GetElementType(), "图像和标量须使用相同的 FP16 / FP32 类型");
    require(half == config.fp16, "模型精度与 --fp16 选项不符");
    if (backend == "trt") require(split, "当前 TensorRT profile 面向 v2 分头模型");
    logitsTypes[0] = outputType(split ? "open_logits" : "logits");
    if (split) logitsTypes[1] = outputType("chord_logits");
}

ONNXTensorElementDataType Network::outputType(std::string_view outputName) const {
    Ort::AllocatorWithDefaultOptions allocator;
    for (std::size_t i = 0; i < session.GetOutputCount(); ++i)
        if (session.GetOutputNameAllocated(i, allocator).get() == outputName)
            return session.GetOutputTypeInfo(i).GetTensorTypeAndShapeInfo().GetElementType();
    throw std::runtime_error("ONNX 缺少输出 " + std::string(outputName));
}

Network::Plan &Network::prepare(Shape shape) {
    for (Plan &plan : plans) if (plan.shape == shape) return plan;
    const ONNXTensorElementDataType floats = half ? ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16 : ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT;
    constexpr ONNXTensorElementDataType indices = ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64;
    constexpr ONNXTensorElementDataType flags = ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8;
    Plan &plan = plans.emplace_back(shape, session);
    const int n = shape.arms, mask = split ? shape.chords : n;
    std::size_t &s = plan.inputBytes;
    plan.inputs[0] = Tensor(floats, {shape.boards, 20, 16, 16}, s);
    plan.inputs[1] = Tensor(indices, {n}, s);
    plan.inputs[2] = Tensor(indices, {n}, s);
    plan.inputs[3] = Tensor(floats, {n, 10}, s);
    plan.inputs[4] = Tensor(flags, {mask, 8}, s);
    plan.inputs[5] = Tensor(flags, {mask, 8}, s);
    const char *names[]{"image", "board", "cell", "scalars", "add", "reveal", "opens", "chords"};
    const int ranks[]{4, 1, 1, 2, 2, 2, 1, 1};
    if (split) {
        plan.inputs[6] = Tensor(indices, {shape.opens}, s);
        plan.inputs[7] = Tensor(indices, {shape.chords}, s);
    }
    const char *first = split ? "open_logits" : "logits";
    plan.outputs[0] = Tensor(logitsTypes[0], {split ? shape.opens : n}, plan.outputBytes);
    if (split) plan.outputs[1] = Tensor(logitsTypes[1], {shape.chords}, plan.outputBytes);
    if (plan.inputBytes > input.capacity || plan.outputBytes > output.capacity) {
        while (plans.size() > 1) plans.pop_front();
        input.reserve(plan.inputBytes);
        output.reserve(plan.outputBytes);
    }
    for (int i = 0; i < (split ? 8 : 6); ++i) {
        Ort::Value value = plan.inputs[i].view(gpu, input.device, ranks[i]);
        plan.binding.BindInput(names[i], value);
    }
    Ort::Value value = plan.outputs[0].view(gpu, output.device, 1);
    plan.binding.BindOutput(first, value);
    if (split) {
        Ort::Value chord = plan.outputs[1].view(gpu, output.device, 1);
        plan.binding.BindOutput("chord_logits", chord);
    }
    if (plans.size() > 512) plans.pop_front();
    ++rebound;
    return plan;
}

Network::Shape Network::shapeFor(int positions, int candidates, int openCount, int chordCount) const {
    // 候选轴按小粒度对齐以复用绑定。棋盘轴按实际局面数运行。
    const auto align = [&](int n) {
        if (positions <= 1) return std::max(1, n);
        const int step = split && backend == "trt" ? std::max(256, positions * 32) : 128;
        return std::min(maxArms, std::max(step, (n + step - 1) / step * step));
    };
    require(candidates <= maxArms, "单批候选数超出 GPU profile");
    const int opens = align(openCount), chords = align(chordCount);
    const int arms = split && backend == "trt" && positions > 1 ? std::min(maxArms, opens + chords) : align(candidates);
    return {positions, arms, opens, chords};
}

template <typename T>
T *Network::pinned(const Tensor &tensor) const { return reinterpret_cast<T *>(input.host + tensor.offset); }

template <typename Precision>
void Network::packFrames(const Plan &plan, mss::span<const Frame *const> frames) {
    const auto copyFloats = [](Precision *dst, const float *src, int n) {
        if constexpr (std::is_same_v<Precision, float>) std::memcpy(dst, src, n * sizeof(float));
        else if (__builtin_cpu_supports("f16c")) convertHalf(src, dst, n);
        else for (int i = 0; i < n; ++i) dst[i] = Ort::Float16_t(src[i]).val;
    };
    const std::array<Tensor, 8> &t = plan.inputs;
    Precision *image = pinned<Precision>(t[0]), *scalar = pinned<Precision>(t[3]);
    std::int64_t *boards = pinned<std::int64_t>(t[1]);
    std::int64_t *cell = pinned<std::int64_t>(t[2]);
    unsigned char *add = pinned<unsigned char>(t[4]);
    unsigned char *reveal = pinned<unsigned char>(t[5]);
    std::int64_t *opens = pinned<std::int64_t>(t[6]);
    std::int64_t *chords = pinned<std::int64_t>(t[7]);
    int index = 0, open = 0, chord = 0, masks = 0;
    for (int board = 0; board < (int)frames.size; ++board) {
        const Frame &frame = *frames[board];
        copyFloats(image + board * 20 * cells, frame.planes.data(), 20 * cells);
        for (const Arm &arm : frame.arms) {
            const bool doubleClick = arm.scalars[0] != 0;
            boards[index] = board;
            cell[index] = arm.cell;
            copyFloats(scalar + index * 10, arm.scalars, 10);
            if (split) {
                if (doubleClick) chords[chord++] = index;
                else opens[open++] = index;
            }
            if (doubleClick || !split) {
                std::memcpy(add + masks * 8, bitsByMask[arm.add].data(), 8);
                std::memcpy(reveal + masks * 8, bitsByMask[arm.reveal].data(), 8);
                ++masks;
            }
            ++index;
        }
    }
    std::fill(boards + index, boards + t[1].length, 0);
    std::fill(cell + index, cell + t[2].length, 0);
    std::fill(scalar + index * 10, scalar + t[3].length, 0);
    std::fill(add + 8 * masks, add + t[4].length, 0);
    std::fill(reveal + 8 * masks, reveal + t[5].length, 0);
    if (split) {
        std::fill(opens + open, opens + t[6].length, 0);
        std::fill(chords + chord, chords + t[7].length, 0);
    }
}

void Network::runFrames(span<const Frame *const> frames, std::vector<float> &values) {
    const Clock::time_point begin = Clock::now();
    cudaCheck(cudaSetDevice(device));
    int arms = 0, chords = 0;
    for (const Frame *frame : frames) {
        arms += frame->arms.size();
        chords += frame->chordCount;
    }
    const int opens = arms - chords;
    Plan &plan = prepare(shapeFor(frames.size, arms, split ? opens : 0, split ? chords : 0));
    if (half) packFrames<unsigned short>(plan, frames);
    else packFrames<float>(plan, frames);
    execute(plan, arms, split ? opens : 0, split ? chords : 0, values, begin);
}

void Network::execute(Plan &plan, int arms, int opens, int chords, std::vector<float> &values, Clock::time_point begin) {
    const Clock::time_point ready = Clock::now();
    input.upload(plan.inputBytes);
    const Clock::time_point dispatched = Clock::now();
    session.Run(Ort::RunOptions{nullptr}, plan.binding);
    plan.binding.SynchronizeOutputs();
    const Clock::time_point finished = Clock::now();
    output.download(plan.outputBytes);
    values.resize(arms);
    if (split) {
        unpack(plan.outputs[0], {pinned<std::int64_t>(plan.inputs[6]), opens}, values);
        unpack(plan.outputs[1], {pinned<std::int64_t>(plan.inputs[7]), chords}, values);
    } else {
        const Tensor &tensor = plan.outputs[0];
        const unsigned char *bytes = output.host + tensor.offset;
        if (tensor.type == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT)
            std::memcpy(values.data(), bytes, values.size() * sizeof(float));
        else {
            const Ort::Float16_t *data = reinterpret_cast<const Ort::Float16_t *>(bytes);
            for (std::size_t i = 0; i < values.size(); ++i) values[i] = data[i].ToFloat();
        }
    }
    packedSeconds += std::chrono::duration<double>(ready - begin).count();
    inferenceSeconds += std::chrono::duration<double>(finished - dispatched).count();
    totalSeconds += std::chrono::duration<double>(Clock::now() - begin).count();
}

void Network::unpack(const Tensor &tensor, mss::span<const std::int64_t> indices, std::vector<float> &values) {
    const unsigned char *bytes = output.host + tensor.offset;
    if (tensor.type == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT) {
        const float *data = reinterpret_cast<const float *>(bytes);
        for (int i = 0; i < indices.size; ++i) values[indices[i]] = data[i];
    } else {
        const Ort::Float16_t *data = reinterpret_cast<const Ort::Float16_t *>(bytes);
        for (int i = 0; i < indices.size; ++i) values[indices[i]] = data[i].ToFloat();
    }
}

} // 命名空间 mss::nn_trainer
