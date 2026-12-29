#include "algo/thrp_engine/board_gen/eff_board_gen.h"

#ifndef __EMSCRIPTEN__

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <thread>

#include "core/algorithm/rng.h"
#include "core/assert.h"

namespace mss::thrp {

bool EffBoardGen::findParallel(int rows, int cols, int mines, U128 seed, const Config &config, Result &result,
                               int threads, int attemptBudget, const std::function<void(const Progress &)> &onProgress,
                               const std::function<bool()> &keepRunning) {
    assert_(threads > 0 && attemptBudget >= 0, "线程数或找盘额度无效");
    const int count = attemptBudget ? std::min(threads, attemptBudget) : threads;
    if (count == 1) {
        const bool found = find(rows, cols, mines, seed, config, result, [&](const Progress &p) {
            if (!(p.attempts & 1023)) onProgress(p);
            return !attemptBudget || p.attempts < attemptBudget;
        }, keepRunning);
        onProgress({result.attempts, result.domCalls});
        return found;
    }

    struct alignas(64) Worker {
        U128 seed;
        Result result;
        std::thread thread;
    };
    prepareFind(rows, cols, mines, seed, config, result);
    std::unique_ptr<Worker[]> workers(new Worker[count]);
    Random seeder(seed.lo, seed.hi);
    for (int i = 0; i < count; ++i) workers[i].seed = {seeder.next(), seeder.next()};
    result.nextSeed = {seeder.next(), seeder.next()};

    std::atomic<bool> done{false}, failed{false};
    std::atomic<int> winner{-1};
    std::mutex mutex;
    Progress total{};
    auto run = [&](int id) {
        try {
            Worker &worker = workers[id];
            Result &local = worker.result;
            const int quota = attemptBudget / count + (id < attemptBudget % count);
            Progress reported{};
            // 各线程分批补上增量，计数合并与回调共用同一把锁，保证进度单调。
            auto report = [&](const Progress &p) {
                std::lock_guard<std::mutex> lock(mutex);
                total.attempts += p.attempts - reported.attempts;
                total.domCalls += p.domCalls - reported.domCalls;
                reported = p;
                onProgress(total);
            };
            const bool found = find(rows, cols, mines, worker.seed, config, local, [&](const Progress &p) {
                if (!(p.attempts & 1023) || p.domCalls - reported.domCalls >= 32) report(p);
                return !quota || p.attempts < quota;
            }, [&] {
                if (done.load(std::memory_order_relaxed)) return false;
                if (keepRunning()) return true;
                done.store(true, std::memory_order_relaxed);
                return false;
            });
            if (found) {
                int expected = -1;
                winner.compare_exchange_strong(expected, id);
                done.store(true, std::memory_order_relaxed);
            }
            if (local.attempts != reported.attempts || local.domCalls != reported.domCalls)
                report({local.attempts, local.domCalls});
        } catch (...) {
            failed.store(true);
            done.store(true);
        }
    };
    int launched = 1;
    try {
        for (; launched < count && !done.load(std::memory_order_relaxed); ++launched)
            workers[launched].thread = std::thread(run, launched);
        if (!done.load(std::memory_order_relaxed)) run(0);
    } catch (...) {
        failed.store(true);
        done.store(true);
    }
    for (int i = 1; i < launched; ++i) workers[i].thread.join();
    assert_(!failed.load(), "并行找盘线程启动或执行失败");

    result.attempts = total.attempts;
    result.domCalls = total.domCalls;
    const int won = winner.load();
    if (won < 0) {
        Grid<char>().swap(result.mines);
        return false;
    }
    Result &best = workers[won].result;
    result.mines.swap(best.mines);
    result.opening.swap(best.opening);
    result.seed = best.seed;
    result.threeBV = best.threeBV;
    result.dom = best.dom;
    return true;
}

} // 命名空间 mss::thrp

#endif
