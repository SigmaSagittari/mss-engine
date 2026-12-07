#include "composer.h"
#include "distiller.h"
#include "evaluator.h"
#include "sampler.h"

#include "core/assert.h"
#include "core/compiler.h"

#include <charconv>
#include <fstream>
#include <iostream>
#include <memory>
#include <string_view>

namespace mss::nn_trainer {

struct CommandLine {
    struct Option {
        std::string_view name, value;
        bool used;
    };

    std::unique_ptr<Option[]> options;
    int count;

    CommandLine(int argc, char **argv) : options(new Option[argc]), count(0) {
        for (int i = 2; i < argc; ++i) {
            const std::string_view name = argv[i];
            assert_(name.starts_with("--"), "命令行参数须以 -- 开头");
            for (int j = 0; j < count; ++j) assert_(options[j].name != name, "命令行参数重复");
            std::string_view value;
            if (i + 1 < argc && !std::string_view(argv[i + 1]).starts_with("--")) value = argv[++i];
            options[count++] = {name, value, false};
        }
    }

    Option *find(std::string_view name) {
        for (int i = 0; i < count; ++i) {
            if (options[i].name == name) {
                options[i].used = true;
                return &options[i];
            }
        }
        return nullptr;
    }

    std::string_view value(std::string_view name, std::string_view fallback = {}) {
        const Option *option = find(name);
        if (!option) return fallback;
        assert_(!option->value.empty(), "命令行选项缺少值");
        return option->value;
    }

    bool flag(std::string_view name) {
        const Option *option = find(name);
        if (!option) return false;
        assert_(option->value.empty(), "命令行开关不接收值");
        return true;
    }

    template <typename T> T number(std::string_view name, T fallback) {
        const std::string_view text = value(name);
        if (text.empty()) return fallback;
        T result;
        const std::from_chars_result read = std::from_chars(text.data(), text.data() + text.size(), result);
        assert_(read.ec == std::errc{} && read.ptr == text.data() + text.size(), "命令行数值无效");
        return result;
    }

    std::filesystem::path path(std::string_view name, bool required) {
        const std::string_view text = value(name);
        assert_(!required || !text.empty(), "缺少必需的文件或目录选项");
        return std::filesystem::path(text);
    }

    void finish() {
        for (int i = 0; i < count; ++i)
            if (!options[i].used) assert_(false, std::string("未知选项 ") + std::string(options[i].name));
    }

    InferReservoir::Config inference() {
        const std::string_view backend = value("--backend", "cuda");
        assert_(backend == "cuda" || backend == "trt", "推理后端须为 cuda 或 trt");
        const int device = number("--device", 0);
        const int batch = number("--batch-size", 256), pending = number("--reservoir", 1024);
        return {backend == "trt" ? InferReservoir::Config::Backend::TensorRT : InferReservoir::Config::Backend::Cuda,
                device, batch, pending, value("--trt-cache", "trt-cache")};
    }

    Policy policy(const std::filesystem::path &file) {
        if (file.extension() == ".json") return Composer().read(file);
        return SingleNet(file);
    }

    int run(std::string_view operation) {
        if (operation == "sample") {
            const SingleNet net(path("--model", true));
            const std::filesystem::path out = path("--out-dir", true);
            const unsigned long long target = number("--target-samples", 0ULL);
            assert_(target > 0, "采样目标须为正数");
            const Sampler::Config config(inference(), number("--workers", 15));
            finish();
            Sampler().sample(net, out, target, config);
        } else if (operation == "compose") {
            const SingleNet first(path("--nn1", true));
            const std::filesystem::path second = path("--nn2", false), output = path("--out", true);
            const CombineParams params(number("--alpha", 1.f), number("--tau", 0.f), flag("--d4"));
            finish();
            Composer composer;
            const CompositePolicy result = second.empty() ? composer.compose(first, params) : composer.compose(first, SingleNet(second), params);
            composer.write(result, output);
        } else if (operation == "evaluate") {
            const std::filesystem::path first = path("--policy", true), second = path("--against", false);
            const std::filesystem::path replay = path("--replay-from", false), output = path("--out", false);
            const int count = number("--games", 0);
            assert_(replay.empty() ? count > 0 : count == 0, "选择新盘数量，或仅从报告回放");
            const ParallelGameRunner::Config config(inference(), number("--workers", 15));
            finish();
            const Evaluator::Games games = replay.empty() ? Evaluator::Games(ParallelGameRunner::FreshGames(count)) : Evaluator::Games(replay);
            const Policy primary = policy(first);
            const Evaluator::EvalReport report = second.empty()
                ? Evaluator().evaluate(primary, games, config)
                : Evaluator().evaluate(primary, policy(second), games, config);
            if (output.empty()) std::cout << report;
            else {
                std::ofstream out(output, std::ios::binary | std::ios::trunc);
                out << report;
                out.close();
                assert_((bool)out, "无法写入评测报告");
            }
        } else if (operation == "distill-collect") {
            const std::filesystem::path teacher = path("--teacher", true), sampleDir = path("--sample-dir", true);
            const int train = number("--games", 0), validation = number("--val-games", 0);
            const ParallelGameRunner::Config runner(inference(), number("--workers", 15));
            const Distiller::Config config(runner, number("--per-game", 2));
            finish();
            Distiller().collect(policy(teacher), train, validation, sampleDir, config);
        } else assert_(false, "未知的神经网络算子");
        return 0;
    }
};

} // 命名空间 mss::nn_trainer

int main(int argc, char **argv) {
    mss::FloatingPoint().initializeThread();
    if (argc < 2 || std::string_view(argv[1]) == "--help") {
        std::cout << "用法见 code/tools/NN_trainer/README.md\n";
        return 0;
    }
    try {
        return mss::nn_trainer::CommandLine(argc, argv).run(argv[1]);
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        mss::assert_(false, error.what());
    }
    __builtin_unreachable();
}
