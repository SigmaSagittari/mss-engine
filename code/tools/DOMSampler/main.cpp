#include "files.h"
#include "train_data.h"
#ifdef MSS_DOM_ROOTS
#include "tools/NN_trainer/infer_reservoir.h"
#endif

#include <charconv>
#include <limits>
#include <string_view>

namespace mss::dom_sampler {

void sampleDom(const std::filesystem::path &roots, const std::filesystem::path &out, int workers, int draws,
               int index, const std::filesystem::path &layouts);
#ifdef MSS_DOM_ROOTS
void sampleRoots(const std::filesystem::path &model, const std::filesystem::path &out, int target, int workers,
                 const nn_trainer::InferReservoir::Config &inference);
#endif

struct Command {
    int integer(std::string_view value, int minimum, int maximum = std::numeric_limits<int>::max()) {
        int result{};
        const std::from_chars_result parsed = std::from_chars(value.data(), value.data() + value.size(), result);
        assert_(parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size() && result >= minimum && result <= maximum,
                "整数参数超出范围 " + std::string(value));
        return result;
    }

    void run(int argc, char **argv) {
        const std::string_view action = argc > 1 ? argv[1] : "--help";
        if (action == "--help" || action == "-h" || (argc == 3 && std::string_view(argv[2]) == "--help")) {
            std::puts("dom_sampler sample-roots --model FILE --target-roots N --out FILE [--workers N]\n"
                      "            [--backend cuda|trt] [--device N] [--batch-size N] [--reservoir N] [--trt-cache DIR]\n"
                      "dom_sampler sample-dom --roots FILE --out-dir DIR [--workers N] [--draws N]\n"
                      "dom_sampler sample-dom --roots FILE --out-dir DIR --root-index N --layouts FILE\n"
                      "dom_sampler train-cache --roots FILE --out-dir CORPUS --cache FILE [--workers N] [--root-index N]\n"
                      "dom_sampler train-reference --roots FILE --out-dir CORPUS --root-index N --layouts FILE");
            return;
        }
        if (action == "generation-test") {
            assert_(argc == 2, "生成测试只接受二进制标准输入");
            serveGenerationTest();
            return;
        }
        const bool roots = action == "sample-roots";
        const bool training = action == "train-cache";
        const bool reference = action == "train-reference";
        assert_(roots || training || reference || action == "sample-dom", "未知操作");
#ifndef MSS_DOM_ROOTS
        assert_(!roots, "此 CPU 构建仅支持 sample-dom");
#endif
        int workers = 15, draws = 40000, index = -1;
        std::filesystem::path input, out, layouts, cache;
#ifdef MSS_DOM_ROOTS
        int target = 0;
        nn_trainer::InferReservoir::Config inference(nn_trainer::InferReservoir::Config::Backend::Cuda, 0, 256, 1024, {});
#endif
        for (int i = 2; i < argc; i += 2) {
            const std::string_view key(argv[i]);
            assert_(i + 1 < argc, "参数缺少值 " + std::string(key));
            const std::string_view value(argv[i + 1]);
            if (key == "--workers") workers = integer(value, 1);
            else if (roots ? key == "--model" : key == "--roots") input = value;
            else if (roots ? key == "--out" : key == "--out-dir") out = value;
#ifdef MSS_DOM_ROOTS
            else if (roots && key == "--target-roots") target = integer(value, 1);
            else if (roots && key == "--device") inference.device = integer(value, 0);
            else if (roots && key == "--batch-size") inference.batchSize = integer(value, 1, 256);
            else if (roots && key == "--reservoir") inference.maxPending = integer(value, 1, 1024);
            else if (roots && key == "--trt-cache") inference.trtCache = value;
            else if (roots && key == "--backend") {
                assert_(value == "cuda" || value == "trt", "GPU 后端须为 cuda 或 trt");
                if (value == "trt") inference.backend = nn_trainer::InferReservoir::Config::Backend::TensorRT;
                else inference.backend = nn_trainer::InferReservoir::Config::Backend::Cuda;
            }
#endif
            else if (training && key == "--cache") cache = value;
            else if (action == "sample-dom" && key == "--draws") draws = integer(value, 1);
            else if (!roots && key == "--root-index") index = integer(value, 0);
            else if ((reference || action == "sample-dom") && key == "--layouts") layouts = value;
            else assert_(false, "未知参数 " + std::string(key));
        }
        assert_(!input.empty() && !out.empty(), "需要指定输入和输出路径");
#ifdef MSS_DOM_ROOTS
        if (roots) {
            assert_(target > 0, "需要指定正数 --target-roots");
            sampleRoots(input, out, target, workers, inference);
            return;
        }
#endif
        if (training) {
            assert_(!cache.empty(), "训练缓存需要指定 --cache");
            writeTrainCache(input, out, cache, workers, index);
            return;
        }
        if (reference) {
            assert_(index >= 0 && !layouts.empty(), "训练参考回放需要根序号和输出路径");
            writeTrainReference(input, out, layouts, index);
            return;
        }
        assert_((index >= 0) == !layouts.empty(), "回放须同时指定 --root-index 与 --layouts");
        sampleDom(input, out, workers, draws, index, layouts);
    }
};

} // 命名空间 mss::dom_sampler

int main(int argc, char **argv) {
    try {
        mss::dom_sampler::Command().run(argc, argv);
    } catch (const std::exception &error) {
        std::fprintf(stderr, "%s\n", error.what());
        mss::assert_(false, error.what());
    }
}
