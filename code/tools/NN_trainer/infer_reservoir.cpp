#include "infer_reservoir.h"

#include "core/datastructure/bit_mask.h"
#include "core/assert.h"
#include "core/compiler.h"

#include <fstream>
#include <deque>
#if defined(__MINGW32__) && !defined(_stdcall)
#define _stdcall __stdcall
#endif
#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <semaphore>
#include <thread>

#if defined(__GNUC__) && (defined(__x86_64__) || defined(__i386__))
#include <immintrin.h>
#endif

struct CUstream_st;
struct CUevent_st;

extern "C" {
int cudaSetDevice(int);
int cudaMalloc(void **, std::size_t);
int cudaFree(void *);
int cudaHostAlloc(void **, std::size_t, unsigned int);
int cudaFreeHost(void *);
int cudaMemcpyAsync(void *, const void *, std::size_t, int, CUstream_st *);
int cudaStreamCreateWithFlags(CUstream_st **, unsigned int);
int cudaStreamSynchronize(CUstream_st *);
int cudaStreamDestroy(CUstream_st *);
int cudaStreamWaitEvent(CUstream_st *, CUevent_st *, unsigned int);
int cudaEventCreateWithFlags(CUevent_st **, unsigned int);
int cudaEventRecord(CUevent_st *, CUstream_st *);
int cudaEventSynchronize(CUevent_st *);
int cudaEventElapsedTime(float *, CUevent_st *, CUevent_st *);
int cudaEventDestroy(CUevent_st *);
const char *cudaGetErrorString(int);
}

namespace mss::nn_trainer {

struct InferReservoir::Pool::State {
    using Clock = std::chrono::steady_clock;
    enum : int { maxArms = 75000, records = 4, lanes = 2, planes = 20 * 256 };

    struct Device {
        void check(int error) const {
            if (error) assert_(false, cudaGetErrorString(error));
        }
    };

    struct Symmetries {
        unsigned short cells[8][256];
        unsigned char masks[8][256][256];

        Symmetries() : masks{} {
            thrp::Topology board; board.reset(16, 16);
            
            for (int t = 0; t < 8; ++t) {
                for (int cell = 0; cell < 256; ++cell) {
                    int row = cell / 16, col = cell % 16;
                    if (t >= 4) col = 15 - col;
                    for (int turn = 0; turn < t % 4; ++turn) {
                        const int oldRow = row;
                        row = col;
                        col = 15 - oldRow;
                    }
                    cells[t][cell] = row * 16 + col;
                }
                for (int cell = 0; cell < 256; ++cell) {
                    span<const int> before = board.adjacent(cell);
                    span<const int> after = board.adjacent(cells[t][cell]);
                    for (int i = 0; i < before.size; ++i) {
                        const int at = cells[t][before[i]];
                        int bit = 0;
                        while (after[bit] != at) ++bit;
                        for (int mask = 0; mask < 256; ++mask)
                            if (mask & (1 << i)) masks[t][cell][mask] |= 1 << bit;
                    }
                }
            }
        }
    };

    struct Frame {
        vector<unsigned short> image, scalars;
        vector<std::int64_t> cells;
        vector<int> opens, chords;
        vector<unsigned char> add, reveal;

#if defined(__GNUC__) && (defined(__x86_64__) || defined(__i386__))
        __attribute__((target("avx,f16c"))) void fastHalf(const float *source, unsigned short *dest, int count) const {
            int i = 0;
            for (; i + 8 <= count; i += 8)
                _mm_storeu_si128((__m128i *)(dest + i), _mm256_cvtps_ph(_mm256_loadu_ps(source + i), 0));
            for (; i < count; ++i) dest[i] = _cvtss_sh(source[i], 0);
        }

        __attribute__((target("avx,f16c"))) void fastImage(const Input &input) {
            for (int p = 0; p < 20; ++p)
                for (int y = 0; y < 16; ++y) fastHalf(input.boardFeatures.data + p * 256 + y * 16, image.data + p * 256 + y * 16, 16);
        }
#endif

        void half(const float *source, unsigned short *dest, int count, bool vectorized) const {
#if defined(__GNUC__) && (defined(__x86_64__) || defined(__i386__))
            if (vectorized) {
                fastHalf(source, dest, count);
                return;
            }
#else
            (void)vectorized;
#endif
            for (int i = 0; i < count; ++i) dest[i] = Ort::Float16_t(source[i]).val;
        }

        void fill(const vector<thrp::Move> &moves, const Input &input, bool vectorized) {
            image.resize(planes);
#if defined(__GNUC__) && (defined(__x86_64__) || defined(__i386__))
            if (vectorized) fastImage(input);
            else
#endif
                for (int p = 0; p < 20; ++p)
                    for (int y = 0; y < 16; ++y) half(input.boardFeatures.data + p * 256 + y * 16, image.data + p * 256 + y * 16, 16, false);
            const int count = moves.size;
            cells.resize(count);
            scalars.resize(9 * count);
            opens.clear();
            chords.clear();
            add.clear();
            reveal.clear();
            for (int i = 0; i < count; ++i) {
                const thrp::Move &move = moves[i];
                cells[i] = move.cell;
                half(input.candidateFeatures[i], scalars.data + 9 * i, 9, vectorized);
                if (move.kind == thrp::Move::Kind::Chord) {
                    chords.push_back(i);
                    add.push_back(move.addFlags);
                    reveal.push_back(input.moves[i].opened);
                } else opens.push_back(i);
            }
        }
    };

    struct Job {
        Frame frame;
        vector<float> second;
        vector<float> *scores;
        unsigned long long priority, serial;
        int tag;

        Job() : scores(nullptr), priority(0), serial(0), tag(0) {}
    };

    struct Batch {
        std::unique_ptr<int[]> jobs;
        int count, arms;
        Clock::duration packing, computing;

        Batch() : count(0), arms(0), packing{}, computing{} {}
    };

    struct Model {
        struct Buffer {
            unsigned char *host, *device;

            Buffer() : host(nullptr), device(nullptr) {}
            ~Buffer() {
                if (device) cudaFree(device);
                if (host) cudaFreeHost(host);
            }
            void allocate(std::size_t bytes) {
                Device().check(cudaHostAlloc((void **)&host, bytes, 0));
                Device().check(cudaMalloc((void **)&device, bytes));
            }
        };

        struct Shape {
            int boards, arms, opens, chords;
            bool operator==(const Shape &) const = default;
        };

        struct Tensor {
            std::int64_t shape[4];
            std::size_t offset, bytes;
            ONNXTensorElementDataType type;

            Tensor() : shape{}, offset(0), bytes(0), type{} {}
            Tensor(ONNXTensorElementDataType type, std::initializer_list<std::int64_t> dims, std::size_t &end)
                : shape{}, offset((end + 255) & ~(std::size_t)255), bytes(1), type(type) {
                std::copy(dims.begin(), dims.end(), shape);
                for (std::int64_t dim : dims) bytes *= dim;
                bytes *= type == ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64 ? 8 : type == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ? 4
                    : type == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16 ? 2 : 1;
                end = offset + bytes;
            }
            Ort::Value view(const Ort::MemoryInfo &memory, unsigned char *base, int rank) const {
                return Ort::Value::CreateTensor(memory, base + offset, bytes, shape, rank, type);
            }
        };

        struct Plan {
            Shape shape;
            Ort::IoBinding binding;
            Tensor opens, chords;
            std::size_t bytes;
            Plan *next;

            Plan(Shape shape, Ort::Session &session, Plan *next) : shape(shape), binding(session), bytes(0), next(next) {}
        };

        struct Packed {
            // 危险：pack 覆写后才能上传及推理。
            Shape shape;
            Tensor tensors[8];
            std::size_t bytes;
        };

        Ort::MemoryInfo memory;
        Ort::Session session;
        Ort::Allocator pinned;
        Ort::RunOptions runOptions;
        bool tensorRT;
        Buffer inputs[lanes], outputs[lanes];
        Packed packed[records];
        Plan *plans[lanes];
        int planCounts[lanes];
        std::size_t chordOffsets[lanes];
        CUstream_st *upload, *compute, *download;
        CUevent_st *uploaded[records], *computed[lanes], *complete[lanes], *starts[lanes], *ends[lanes];

        Model(Ort::Env &env, const SingleNet &net, const Config &config)
            : memory("Cuda", OrtDeviceAllocator, config.device, OrtMemTypeDefault), session(nullptr), pinned(nullptr),
              tensorRT(config.backend == Config::Backend::TensorRT), plans{}, planCounts{}, chordOffsets{},
              upload(nullptr), compute(nullptr), download(nullptr), uploaded{}, computed{}, complete{}, starts{}, ends{} {
            Device gpu;
            gpu.check(cudaSetDevice(config.device));
            gpu.check(cudaStreamCreateWithFlags(&upload, 1));
            gpu.check(cudaStreamCreateWithFlags(&compute, 1));
            gpu.check(cudaStreamCreateWithFlags(&download, 1));
            for (CUevent_st *&event : uploaded) gpu.check(cudaEventCreateWithFlags(&event, 2));
            for (int slot = 0; slot < lanes; ++slot) {
                gpu.check(cudaEventCreateWithFlags(&computed[slot], 2));
                gpu.check(cudaEventCreateWithFlags(&complete[slot], 2));
                gpu.check(cudaEventCreateWithFlags(&starts[slot], 0));
                gpu.check(cudaEventCreateWithFlags(&ends[slot], 0));
            }
            runOptions.AddConfigEntry("disable_synchronize_execution_providers", "1");
            Ort::SessionOptions options;
            options.SetIntraOpNumThreads(1);
            options.SetInterOpNumThreads(1);
            options.SetGraphOptimizationLevel(ORT_ENABLE_ALL);
            const OrtApi &api = Ort::GetApi();
            const std::string device = std::to_string(config.device);
            if (tensorRT) {
                std::filesystem::create_directories(config.trtCache);
                const std::string cache = config.trtCache.string();
                const auto profile = [](int boards, int arms, int opens, int chords) {
                    const std::string b = std::to_string(boards), a = std::to_string(arms), o = std::to_string(opens), c = std::to_string(chords);
                    return "image:" + b + "x20x16x16,board:" + a + ",cell:" + a + ",scalars:" + a + "x9,add:" + c
                        + "x8,reveal:" + c + "x8,opens:" + o + ",chords:" + c;
                };
                const int optimal = std::min(128, config.batchSize);
                const std::string min = profile(1, 1, 1, 1), opt = profile(optimal, optimal * 24000 / 128, optimal * 11000 / 128, optimal * 13000 / 128),
                                  max = profile(config.batchSize, maxArms, maxArms, maxArms);
                OrtTensorRTProviderOptionsV2 *raw;
                Ort::ThrowOnError(api.CreateTensorRTProviderOptions(&raw));
                std::unique_ptr<OrtTensorRTProviderOptionsV2, decltype(api.ReleaseTensorRTProviderOptions)> trt(raw, api.ReleaseTensorRTProviderOptions);
                const char *keys[]{"device_id", "trt_fp16_enable", "trt_engine_cache_enable", "trt_engine_cache_path",
                                   "trt_profile_min_shapes", "trt_profile_opt_shapes", "trt_profile_max_shapes", "trt_builder_optimization_level"};
                const char *values[]{device.c_str(), "1", "1", cache.c_str(), min.c_str(), opt.c_str(), max.c_str(), "3"};
                Ort::ThrowOnError(api.UpdateTensorRTProviderOptions(trt.get(), keys, values, std::size(keys)));
                Ort::ThrowOnError(api.UpdateTensorRTProviderOptionsWithValue(trt.get(), "user_compute_stream", compute));
                options.AppendExecutionProvider_TensorRT_V2(*trt);
            }
            OrtCUDAProviderOptionsV2 *raw;
            Ort::ThrowOnError(api.CreateCUDAProviderOptions(&raw));
            std::unique_ptr<OrtCUDAProviderOptionsV2, decltype(api.ReleaseCUDAProviderOptions)> cuda(raw, api.ReleaseCUDAProviderOptions);
            const char *keys[]{"device_id", "use_tf32", "cudnn_conv_algo_search", "fuse_conv_bias"};
            const char *values[]{device.c_str(), "1", "HEURISTIC", "0"};
            Ort::ThrowOnError(api.UpdateCUDAProviderOptions(cuda.get(), keys, values, std::size(keys)));
            Ort::ThrowOnError(api.UpdateCUDAProviderOptionsWithValue(cuda.get(), "user_compute_stream", compute));
            options.AppendExecutionProvider_CUDA_V2(*cuda);
            session = Ort::Session(env, net.onnx.c_str(), options);
            const Ort::MemoryInfo pinnedMemory("CudaPinned", OrtArenaAllocator, config.device, OrtMemTypeCPUOutput);
            pinned = Ort::Allocator(session, pinnedMemory);
            validate();
            const std::size_t inBytes = layout({config.batchSize, maxArms, maxArms, maxArms}, packed[0].tensors);
            std::size_t outBytes = 0;
            const Tensor a(ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, {maxArms}, outBytes);
            const Tensor b(ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, {maxArms}, outBytes);
            for (int slot = 0; slot < lanes; ++slot) {
                inputs[slot].allocate(inBytes);
                outputs[slot].allocate(outBytes);
            }
        }

        ~Model() {
            cudaStreamSynchronize(upload);
            cudaStreamSynchronize(compute);
            cudaStreamSynchronize(download);
            for (int slot = 0; slot < lanes; ++slot) {
                while (plans[slot]) {
                    Plan *node = plans[slot];
                    plans[slot] = node->next;
                    delete node;
                }
                cudaEventDestroy(computed[slot]);
                cudaEventDestroy(complete[slot]);
                cudaEventDestroy(starts[slot]);
                cudaEventDestroy(ends[slot]);
            }
            // ORT 释放会话时仍可能向外部计算流提交归还工作区的回调。
            // 让页锁定分配器活过回调，由本线程释放它持有的 CUDA 内存。
            session = Ort::Session(nullptr);
            Device().check(cudaStreamSynchronize(compute));
            pinned = Ort::Allocator(nullptr);
            for (CUevent_st *event : uploaded) cudaEventDestroy(event);
            cudaStreamDestroy(download);
            cudaStreamDestroy(compute);
            cudaStreamDestroy(upload);
        }

        void validate() const {
            const char *names[]{"image", "board", "cell", "scalars", "add", "reveal", "opens", "chords"};
            const int ranks[]{4, 1, 1, 2, 2, 2, 1, 1};
            const ONNXTensorElementDataType types[]{
                ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16, ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64, ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64,
                ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16, ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8, ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8,
                ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64, ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64};
            Ort::AllocatorWithDefaultOptions allocator;
            assert_(session.GetInputCount() == 8 && session.GetOutputCount() == 2, "ONNX 不是单网分头格式");
            for (int i = 0; i < 8; ++i) {
                assert_(std::string_view(session.GetInputNameAllocated(i, allocator).get()) == names[i], "ONNX 输入名称或次序错误");
                const Ort::TypeInfo type = session.GetInputTypeInfo(i);
                const Ort::ConstTensorTypeAndShapeInfo info = type.GetTensorTypeAndShapeInfo();
                assert_(info.GetElementType() == types[i] && (int)info.GetDimensionsCount() == ranks[i], "ONNX 输入类型或维数错误");
                std::int64_t dims[4];
                Ort::ThrowOnError(Ort::GetApi().GetDimensions(info, dims, ranks[i]));
                assert_(dims[0] < 0, "ONNX 输入首轴必须可变");
                if (i == 0) assert_(dims[1] == 20 && dims[2] == 16 && dims[3] == 16, "ONNX 盘面形状错误");
                if (i == 3) assert_(dims[1] == 9, "ONNX 标量形状错误");
                if (i == 4 || i == 5) assert_(dims[1] == 8, "ONNX 掩码形状错误");
            }
            for (int i = 0; i < 2; ++i) {
                const char *name = i == 0 ? "open_logits" : "chord_logits";
                assert_(std::string_view(session.GetOutputNameAllocated(i, allocator).get()) == name, "ONNX 输出名称或次序错误");
                const Ort::TypeInfo type = session.GetOutputTypeInfo(i);
                const Ort::ConstTensorTypeAndShapeInfo info = type.GetTensorTypeAndShapeInfo();
                assert_(info.GetElementType() == ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT && info.GetDimensionsCount() == 1, "ONNX 分数类型或维数错误");
            }
        }

        std::size_t layout(Shape shape, Tensor (&tensors)[8]) const {
            constexpr ONNXTensorElementDataType half = ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT16;
            constexpr ONNXTensorElementDataType index = ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64;
            constexpr ONNXTensorElementDataType mask = ONNX_TENSOR_ELEMENT_DATA_TYPE_UINT8;
            std::size_t bytes = 0;
            tensors[0] = Tensor(half, {shape.boards, 20, 16, 16}, bytes);
            tensors[1] = Tensor(index, {shape.arms}, bytes);
            tensors[2] = Tensor(index, {shape.arms}, bytes);
            tensors[3] = Tensor(half, {shape.arms, 9}, bytes);
            tensors[4] = Tensor(mask, {shape.chords, 8}, bytes);
            tensors[5] = Tensor(mask, {shape.chords, 8}, bytes);
            tensors[6] = Tensor(index, {shape.opens}, bytes);
            tensors[7] = Tensor(index, {shape.chords}, bytes);
            return bytes;
        }

        Shape shape(int boards, int arms, int opens, int chords) const {
            const auto align = [&](int count) {
                if (boards <= 1) return std::max(1, count);
                const int step = tensorRT ? std::max(256, boards * 32) : 128;
                return std::min((int)maxArms, std::max(step, (count + step - 1) / step * step));
            };
            opens = align(opens);
            chords = align(chords);
            return {boards, tensorRT && boards > 1 ? std::min((int)maxArms, opens + chords) : align(arms), opens, chords};
        }

        Plan &bind(int slot, const Packed &data) {
            for (Plan *plan = plans[slot]; plan; plan = plan->next) if (plan->shape == data.shape) return *plan;
            Plan *plan = new Plan(data.shape, session, plans[slot]);
            plans[slot] = plan;
            const char *names[]{"image", "board", "cell", "scalars", "add", "reveal", "opens", "chords"};
            const int ranks[]{4, 1, 1, 2, 2, 2, 1, 1};
            for (int i = 0; i < 8; ++i) {
                Ort::Value value = data.tensors[i].view(memory, inputs[slot].device, ranks[i]);
                plan->binding.BindInput(names[i], value);
            }
            plan->opens = Tensor(ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, {data.shape.opens}, plan->bytes);
            plan->chords = Tensor(ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, {data.shape.chords}, plan->bytes);
            Ort::Value open = plan->opens.view(memory, outputs[slot].device, 1);
            Ort::Value chord = plan->chords.view(memory, outputs[slot].device, 1);
            plan->binding.BindOutput("open_logits", open);
            plan->binding.BindOutput("chord_logits", chord);
            if (planCounts[slot] < 512) ++planCounts[slot];
            else {
                Plan *tail = plan;
                while (tail->next->next) tail = tail->next;
                delete tail->next;
                tail->next = nullptr;
            }
            return *plan;
        }

        void pack(unsigned long long batchIndex, const Batch &batch, const Job *jobs,
                  const Symmetries *symmetry, int transform) {
            struct Bits {
                unsigned char mask[256][8];
                constexpr Bits() : mask{} {
                    for (int value = 0; value < 256; ++value)
                        for (int bit = 0; bit < 8; ++bit) mask[value][bit] = (value >> bit) & 1;
                }
            };
            static constexpr Bits bits;
            int opens = 0, chords = 0;
            for (int i = 0; i < batch.count; ++i) {
                const Frame &frame = jobs[batch.jobs[i]].frame;
                opens += frame.opens.size;
                chords += frame.chords.size;
            }
            Packed &data = packed[batchIndex % records];
            data.shape = shape(batch.count, batch.arms, opens, chords);
            data.bytes = layout(data.shape, data.tensors);
            unsigned char *host = inputs[batchIndex % lanes].host;
            const Tensor *t = data.tensors;
            unsigned short *image = (unsigned short *)(host + t[0].offset);
            std::int64_t *board = (std::int64_t *)(host + t[1].offset);
            std::int64_t *cells = (std::int64_t *)(host + t[2].offset);
            unsigned short *scalars = (unsigned short *)(host + t[3].offset);
            unsigned char *add = host + t[4].offset, *reveal = host + t[5].offset;
            std::int64_t *openIndices = (std::int64_t *)(host + t[6].offset), *chordIndices = (std::int64_t *)(host + t[7].offset);
            int base = 0, o = 0, c = 0;
            for (int b = 0; b < batch.count; ++b) {
                const Frame &frame = jobs[batch.jobs[b]].frame;
                const int count = frame.cells.size;
                if (transform) {
                    const unsigned short *map = symmetry->cells[transform];
                    for (int p = 0; p < 20; ++p)
                        for (int i = 0; i < 256; ++i) image[b * planes + p * 256 + map[i]] = frame.image[p * 256 + i];
                    for (int i = 0; i < count; ++i) cells[base + i] = map[frame.cells[i]];
                } else {
                    std::memcpy(image + b * planes, frame.image.data, t[0].bytes / batch.count);
                    std::memcpy(cells + base, frame.cells.data, count * sizeof(std::int64_t));
                }
                std::fill_n(board + base, count, b);
                std::memcpy(scalars + 9 * base, frame.scalars.data, 9 * count * sizeof(unsigned short));
                for (int i = 0; i < (int)frame.opens.size; ++i) openIndices[o++] = base + frame.opens[i];
                for (int i = 0; i < (int)frame.chords.size; ++i) {
                    const int index = frame.chords[i];
                    const unsigned char *map = transform ? symmetry->masks[transform][frame.cells[index]] : nullptr;
                    std::memcpy(add + 8 * c, bits.mask[map ? map[frame.add[i]] : frame.add[i]], 8);
                    std::memcpy(reveal + 8 * c, bits.mask[map ? map[frame.reveal[i]] : frame.reveal[i]], 8);
                    chordIndices[c++] = base + index;
                }
                base += count;
            }
            std::fill(board + base, board + data.shape.arms, 0);
            std::fill(cells + base, cells + data.shape.arms, 0);
            std::fill(scalars + 9 * base, scalars + 9 * data.shape.arms, 0);
            std::fill(add + 8 * c, add + 8 * data.shape.chords, 0);
            std::fill(reveal + 8 * c, reveal + 8 * data.shape.chords, 0);
            std::fill(openIndices + o, openIndices + data.shape.opens, 0);
            std::fill(chordIndices + c, chordIndices + data.shape.chords, 0);
        }

        void waitHost(unsigned long long index) {
            if (index >= lanes) Device().check(cudaEventSynchronize(uploaded[(index - lanes) % records]));
        }

        void sendInput(unsigned long long index) {
            const int slot = index % lanes, record = index % records;
            Device gpu;
            if (index >= lanes) gpu.check(cudaStreamWaitEvent(upload, computed[slot], 0));
            gpu.check(cudaMemcpyAsync(inputs[slot].device, inputs[slot].host, packed[record].bytes, 1, upload));
            gpu.check(cudaEventRecord(uploaded[record], upload));
        }

        void forward(unsigned long long index) {
            const int slot = index % lanes, record = index % records;
            Device gpu;
            Plan &plan = bind(slot, packed[record]);
            gpu.check(cudaStreamWaitEvent(compute, uploaded[record], 0));
            gpu.check(cudaEventRecord(starts[slot], compute));
            session.Run(runOptions, plan.binding);
            gpu.check(cudaEventRecord(ends[slot], compute));
            gpu.check(cudaEventRecord(computed[slot], compute));
            gpu.check(cudaStreamWaitEvent(download, computed[slot], 0));
            gpu.check(cudaMemcpyAsync(outputs[slot].host, outputs[slot].device, plan.bytes, 2, download));
            gpu.check(cudaEventRecord(complete[slot], download));
            chordOffsets[slot] = plan.chords.offset;
        }

        Clock::duration finish(unsigned long long index) {
            const int slot = index % lanes;
            Device gpu;
            gpu.check(cudaEventSynchronize(complete[slot]));
            float elapsed;
            gpu.check(cudaEventElapsedTime(&elapsed, starts[slot], ends[slot]));
            return std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double, std::milli>(elapsed));
        }

        void scatter(unsigned long long index, const Batch &batch, Job *jobs, bool second, bool add, bool combining) const {
            const int slot = index % lanes;
            const float *opens = (const float *)outputs[slot].host, *chords = (const float *)(outputs[slot].host + chordOffsets[slot]);
            int o = 0, c = 0;
            for (int b = 0; b < batch.count; ++b) {
                Job &job = jobs[batch.jobs[b]];
                const Frame &frame = job.frame;
                vector<float> &scores = second ? job.second : *job.scores;
                scores.resize(frame.cells.size);
                const auto write = [&](int at, float value) {
                    if (combining && !std::isfinite(value)) assert_(false, "合成策略的单网输出非有限值");
                    if (add) scores[at] += value;
                    else scores[at] = value;
                };
                for (int i = 0; i < (int)frame.opens.size; ++i) write(frame.opens[i], opens[o++]);
                for (int i = 0; i < (int)frame.chords.size; ++i) write(frame.chords[i], chords[c++]);
            }
        }
    };

    Ort::Env env;
    const int device, batchSize, pendingLimit, capacity;
    const CombineParams strategy;
    const bool paired, vectorized;
    std::unique_ptr<Symmetries> symmetry;
    Model first;
    std::unique_ptr<Model> second;
    std::unique_ptr<Job[]> jobs;
    vector<int> queued, free;
    int building;
    unsigned long long serial, receiving;
    int returned;
    bool closed;
    std::mutex mutex;
    std::condition_variable inputsReady, space;
    Batch batches[records];
    std::counting_semaphore<records> availableRecords, uploaded, computed;
    std::counting_semaphore<lanes> availableInput, availableOutput;
    std::thread packer, sender;

    State(const Policy &policy, const Config &config);
    const SingleNet &primary(const Policy &policy) const;
    bool hasF16c() const;
    bool after(int left, int right) const;
    void take(Batch &batch, Clock::time_point deadline);
    void packLoop();
    void sendLoop();
    bool get(int &tag);
    void combine(const Batch &batch);
};

bool InferReservoir::Pool::State::hasF16c() const {
#if defined(__GNUC__) && (defined(__x86_64__) || defined(__i386__))
    return __builtin_cpu_supports("f16c");
#else
    return false;
#endif
}

const SingleNet &InferReservoir::Pool::State::primary(const Policy &policy) const {
    if (const SingleNet *single = std::get_if<SingleNet>(&policy)) return *single;
    return std::get<CompositePolicy>(policy).nn1;
}

InferReservoir::Pool::State::State(const Policy &policy, const Config &config)
    : env(ORT_LOGGING_LEVEL_ERROR, "NN_trainer"), device(config.device), batchSize(config.batchSize),
      pendingLimit(config.maxPending), capacity(pendingLimit + records * batchSize),
      strategy(std::holds_alternative<CompositePolicy>(policy) ? std::get<CompositePolicy>(policy).strategy : CombineParams(1, 0, false)),
      paired(std::holds_alternative<CompositePolicy>(policy) && std::get<CompositePolicy>(policy).nn2.hasValue()),
      vectorized(hasF16c()), symmetry(strategy.d4 ? new Symmetries : nullptr), first(env, primary(policy), config),
      jobs(new Job[capacity]), building(0), serial(0), receiving(0), returned(0), closed(false),
      availableRecords(records), uploaded(0), computed(0), availableInput(lanes), availableOutput(lanes) {
    if (paired) {
        assert_(strategy.alpha >= 0 && strategy.alpha <= 1 && std::isfinite(strategy.tau) && strategy.tau >= 0, "双网合成参数无效");
        second.reset(new Model(env, *std::get<CompositePolicy>(policy).nn2, config));
    }
    free.resize(capacity);
    queued.resize(pendingLimit);
    queued.clear();
    for (int i = 0; i < capacity; ++i) free[i] = capacity - i - 1;
    for (Batch &batch : batches) batch.jobs.reset(new int[batchSize]);
    if (paired || symmetry) return;
    try {
        packer = std::thread([this] {
            try { packLoop(); } catch (const std::exception &error) { assert_(false, error.what()); }
        });
        sender = std::thread([this] {
            try { sendLoop(); } catch (const std::exception &error) { assert_(false, error.what()); }
        });
    } catch (const std::exception &error) {
        assert_(false, error.what());
    }
}

bool InferReservoir::Pool::State::after(int left, int right) const {
    const Job &a = jobs[left], &b = jobs[right];
    return a.priority == b.priority ? a.serial > b.serial : a.priority > b.priority;
}

void InferReservoir::Pool::State::take(Batch &batch, Clock::time_point deadline) {
    std::unique_lock<std::mutex> lock(mutex);
    inputsReady.wait(lock, [&] { return queued.size || closed; });
    batch.count = batch.arms = 0;
    const auto compare = [&](int a, int b) { return after(a, b); };
    while (batch.count < batchSize) {
        if (!queued.size) {
            if (closed || Clock::now() >= deadline) break;
            if (!inputsReady.wait_until(lock, deadline, [&] { return queued.size || closed; })) break;
            if (!queued.size) break;
        }
        const int id = queued[0];
        const int arms = jobs[id].frame.cells.size;
        if (batch.arms + arms > maxArms) break;
        std::pop_heap(queued.data, queued.data + queued.size, compare);
        --queued.size;
        batch.jobs[batch.count++] = id;
        batch.arms += arms;
        space.notify_one();
    }
}

void InferReservoir::Pool::State::packLoop() {
    Device().check(cudaSetDevice(device));
    Clock::time_point deadline{};
    for (unsigned long long i = 0;; ++i) {
        availableRecords.acquire();
        Batch &batch = batches[i % records];
        const int previous = std::max(1, batch.count);
        take(batch, deadline);
        if (!batch.count) {
            uploaded.release();
            return;
        }
        first.waitHost(i);
        const Clock::time_point started = Clock::now();
        first.pack(i, batch, jobs.get(), nullptr, 0);
        const Clock::duration estimated = batch.computing * std::min(previous, batch.count) / previous
            - batch.packing * batchSize / previous;
        batch.packing = Clock::now() - started;
        availableInput.acquire();
        first.sendInput(i);
        deadline = Clock::now() + std::max(Clock::duration::zero(), estimated);
        uploaded.release();
    }
}

void InferReservoir::Pool::State::sendLoop() {
    Device().check(cudaSetDevice(device));
    for (unsigned long long i = 0;; ++i) {
        uploaded.acquire();
        const Batch &batch = batches[i % records];
        if (!batch.count) {
            computed.release();
            return;
        }
        availableOutput.acquire();
        first.forward(i);
        availableInput.release();
        computed.release();
    }
}

void InferReservoir::Pool::State::combine(const Batch &batch) {
    const int transforms = symmetry ? 8 : 1;
    for (int model = 0; model < (paired ? 2 : 1); ++model) {
        Model &network = model ? *second : first;
        for (int t = 0; t < transforms; ++t) {
            network.pack(0, batch, jobs.get(), symmetry.get(), t);
            network.sendInput(0);
            network.forward(0);
            network.finish(0);
            network.scatter(0, batch, jobs.get(), model != 0, t != 0, true);
        }
    }
    for (int b = 0; b < batch.count; ++b) {
        Job &job = jobs[batch.jobs[b]];
        vector<float> &scores = *job.scores;
        if (!paired) {
            for (int i = 0; i < (int)scores.size; ++i) scores[i] /= transforms;
            continue;
        }
        int best = -1;
        for (int i = 0; i < (int)scores.size; ++i) {
            if (strategy.tau > 0 && (best < 0 || job.second[i] > job.second[best])) best = i;
            scores[i] = strategy.alpha * (scores[i] / transforms) + (1 - strategy.alpha) * (job.second[i] / transforms);
        }
        if (strategy.tau > 0) {
            assert_(best >= 0, "双网回退没有存活候选");
            scores[best] += strategy.tau;
        }
    }
}

bool InferReservoir::Pool::State::get(int &tag) {
    Batch &batch = batches[receiving % records];
    if (!returned) {
        if (paired || symmetry) {
            if (!receiving) Device().check(cudaSetDevice(device));
            take(batch, Clock::now());
            if (!batch.count) return false;
            combine(batch);
        } else {
            if (!receiving) Device().check(cudaSetDevice(device));
            computed.acquire();
            if (!batch.count) return false;
            batch.computing = first.finish(receiving);
            first.scatter(receiving, batch, jobs.get(), false, false, false);
            availableOutput.release();
        }
    }
    const int id = batch.jobs[returned++];
    Job &job = jobs[id];
    tag = job.tag;
    job.scores = nullptr;
    if (returned == batch.count) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            for (int i = 0; i < batch.count; ++i) free.push_back(batch.jobs[i]);
        }
        space.notify_all();
        returned = 0;
        ++receiving;
        if (!paired && !symmetry) availableRecords.release();
    }
    return true;
}

// 单网原始 FP32 直接走引擎，提交线程完成推理，接收线程只取已完成的标签。
struct InferReservoir::Pool::Cpu {
    thrp::Network::Model model;
    std::mutex mutex;
    std::condition_variable ready;
    std::deque<int> completed;
    bool closed;

    Cpu(const std::filesystem::path &file) : model(16, 16), closed(false) {
        std::ifstream stream(file, std::ios::binary);
        vector<float> weights;
        weights.resize(357314);
        stream.read((char *)weights.data, 357314 * sizeof(float));
        assert_(stream && stream.peek() == EOF && model.loadWeights({weights.data, 357314}), "W64 FP32 权重无效");
    }
};

InferReservoir::Pool::Pool(const Policy &policy, const Config &config) : cpu(nullptr), state(nullptr) {
    assert_(config.device >= 0 && config.batchSize > 0 && config.maxPending > 0
            && 4LL * config.batchSize + config.maxPending <= std::numeric_limits<int>::max(), "推理设备、批大小或队列上限无效");
    const SingleNet *single = std::get_if<SingleNet>(&policy);
    if (single && single->onnx.extension() == ".f32") cpu = new Cpu(single->onnx);
    else state = new State(policy, config);
}

InferReservoir::Pool::~Pool() {
    if (cpu) { delete cpu; return; }
    if (state->packer.joinable()) state->packer.join();
    if (state->sender.joinable()) state->sender.join();
    State::Device().check(cudaSetDevice(state->device));
    delete state;
}

void InferReservoir::submit(Pool &pool, int tag, const vector<thrp::Move> &candidates, const Input &input,
                            vector<float> &logits, unsigned long long priority) {
    if (pool.cpu) {
        Pool::Cpu &cpu = *pool.cpu;
        thrp::Network().infer(cpu.model, input, logits);
        std::lock_guard<std::mutex> lock(cpu.mutex);
        cpu.completed.push_back(tag);
        cpu.ready.notify_one();
        return;
    }
    Pool::State &state = *pool.state;
    assert_(candidates.size > 0 && candidates.size <= Pool::State::maxArms && candidates.size == input.moves.size,
            "推理候选和特征数量无效");
    int id;
    {
        std::unique_lock<std::mutex> lock(state.mutex);
        state.space.wait(lock, [&] { return state.free.size && state.queued.size + state.building < state.pendingLimit; });
        id = state.free[--state.free.size];
        ++state.building;
    }
    Pool::State::Job &job = state.jobs[id];
    job.frame.fill(candidates, input, state.vectorized);
    job.tag = tag;
    job.priority = priority;
    job.scores = &logits;
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        job.serial = state.serial++;
        --state.building;
        state.queued.push_back(id);
        std::push_heap(state.queued.data, state.queued.data + state.queued.size, [&](int a, int b) { return state.after(a, b); });
    }
    state.inputsReady.notify_one();
}

bool InferReservoir::receive(Pool &pool, int &tag) {
    if (pool.cpu) {
        Pool::Cpu &cpu = *pool.cpu;
        std::unique_lock<std::mutex> lock(cpu.mutex);
        cpu.ready.wait(lock, [&] { return cpu.closed || !cpu.completed.empty(); });
        if (cpu.completed.empty()) return false;
        tag = cpu.completed.front();
        cpu.completed.pop_front();
        return true;
    }
    try {
        return pool.state->get(tag);
    } catch (const std::exception &error) {
        assert_(false, error.what());
    }
    __builtin_unreachable();
}

void InferReservoir::close(Pool &pool) {
    if (pool.cpu) {
        std::lock_guard<std::mutex> lock(pool.cpu->mutex);
        pool.cpu->closed = true;
        pool.cpu->ready.notify_one();
        return;
    }
    Pool::State &state = *pool.state;
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        state.closed = true;
    }
    state.inputsReady.notify_one();
}

} // 命名空间 mss::nn_trainer
