#include <atomic>
#include <charconv>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <thread>

#include "test/benchmark/thrp_root.h"

namespace sample_thrp_root {

// 信号处理函数只设置无锁标志，工作线程在两个样本之间读取它。
static_assert(std::atomic<bool>::is_always_lock_free);
std::atomic<bool> stop(false);

} // 命名空间 sample_thrp_root

int main(int argc, char *argv[]) {
    int workers = std::thread::hardware_concurrency();
    if (!workers) workers = 1;
    bool highPotential = true;
    const char *directory = "ioe-40000";
    int arg = 1;
    for (; arg < argc; ++arg) {
        if (std::strcmp(argv[arg], "--ordinary") == 0) {
            highPotential = false;
        } else if (std::strcmp(argv[arg], "--workers") == 0 && arg + 1 < argc) {
            const char *value = argv[++arg];
            const char *end = value + std::strlen(value);
            const std::from_chars_result parsed = std::from_chars(value, end, workers);
            if (parsed.ec != std::errc() || parsed.ptr != end || workers <= 0) break;
        } else if (std::strcmp(argv[arg], "--dir") == 0 && arg + 1 < argc && argv[arg + 1][0] && std::strncmp(argv[arg + 1], "--", 2) != 0) {
            directory = argv[++arg];
        } else {
            break;
        }
    }
    if (arg != argc) {
        std::fprintf(stderr, "Usage: sample_thrp_root [--workers N] [--ordinary] [--dir PATH]\n");
        return 2;
    }
    auto requestStop = [](int) { sample_thrp_root::stop.store(true, std::memory_order_relaxed); };
    mss::assert_(std::signal(SIGINT, requestStop) != SIG_ERR && std::signal(SIGTERM, requestStop) != SIG_ERR, "无法注册采集器停机信号");
    std::printf("workers=%d mode=%s dir=%s\n", workers, highPotential ? "high" : "ordinary", directory);
    std::fflush(stdout);
    test::benchmark::ThrPRoot().run(directory, workers, highPotential, &sample_thrp_root::stop);
    return 0;
}
