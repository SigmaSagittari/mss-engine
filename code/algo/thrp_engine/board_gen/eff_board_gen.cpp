#include "algo/thrp_engine/board_gen/eff_board_gen.h"

#ifndef __EMSCRIPTEN__
#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <thread>
#endif

#include "algo/thrp_engine/base/three_bv.h"
#include "algo/thrp_engine/board_gen/astras_zini.h"
#include "algo/thrp_engine/board_gen/beginner.h"
#include "algo/thrp_engine/board_gen/board_draw.h"
#include "algo/thrp_engine/board_gen/expert.h"
#include "algo/thrp_engine/board_gen/intermediate.h"
#include "algo/thrp_engine/dom/dom_solver.h"
#include "core/assert.h"
#include "core/cancellation.h"

namespace mss::thrp {

bool EffBoardGen::tryOnce(int rows, int cols, int mines, BoardDraw &draw, const Config &config, Result &result,
                          long long &domCalls) {
    const Ratio target = config.target;
    const bool middle = rows == 16 && cols == 16 && mines == 40;
    if (middle && target >= Ratio(8, 5)) return Intermediate().tryBoard(draw, target, config.verifyDom, result, domCalls);
    if (rows == 9 && cols == 9 && mines == 10) return Beginner().tryBoard(draw, target, config.verifyDom, result, domCalls);
    if (rows == 16 && cols == 30 && mines == 99 && target >= Ratio(13, 10))
        return Expert().tryBoard(draw, target, config.verifyDom, result, domCalls);

    Grid<char> &candidate = result.mines;
    candidate.resize(rows, cols, 0);
    draw.deal(candidate, mines);
    // 中级低于 160% 时，开启复核就逐盘判断，不按上界与预算的差距淘汰。
    const int extraClicks = config.verifyDom && !middle ? 1 : 0;
    const Astras_zini::Result scan = Astras_zini().solve(candidate, target, extraClicks);
    if (scan.clicks - scan.budget > extraClicks && !(middle && config.verifyDom)) return false;

    auto verify = [&] {
        ++domCalls;
        result.dom = Dom().minimum(candidate, scan.budget);
        return result.dom >= 0;
    };
    // 没有现成的达标打法时，先证明命中再提取开局。无零格盘也可以靠双击达标。
    if (scan.clicks > scan.budget && !verify()) return false;
    ThreeBV().largestOpening(candidate, result.opening);
    if (config.verifyDom && !result.opening.size && result.dom < 0 && !verify()) return false;
    result.threeBV = scan.threeBV;
    return true;
}

U128 EffBoardGen::find(int rows, int cols, int mines, U128 seed, const Config &config, int threads, int attemptBudget,
                       const Callbacks &callbacks) {
    assert_(rows > 0 && cols > 0 && mines >= 0 && mines < 1LL * rows * cols, "盘面尺寸或雷数无效");
    assert_(config.target.numerator > 0 && config.target.denominator > 0, "效率门槛须为有限正数");
    assert_(threads > 0 && attemptBudget >= 0, "线程数或找盘额度无效");
    auto workerLoop = [&](U128 next, int quota, const Callbacks &cb) {
        Cancellation task(cb.keepRunning);
        Result local;
        Progress count{};
        long long reportedCalls = 0;
        bool running = task.running();
        while (running && (!quota || count.attempts < quota)) {
            BoardDraw draw(next);
            local.seed = next;
            local.dom = -1;
            const long long calls = count.domCalls;
            const bool hit = tryOnce(rows, cols, mines, draw, config, local, count.domCalls);
            // DOM 中途取消时保留本盘起点，已发起的复核仍计入调用次数。
            if (task.cancelled()) break;
            ++count.attempts;
            next = {draw.next(), draw.next()};
            if (hit) {
                if (!cb.onHit(local)) break;
                local.opening.clear();
            }
            if (!(count.attempts & 1023) || count.domCalls - reportedCalls >= 32) {
                cb.onProgress(count);
                reportedCalls = count.domCalls;
            }
            if (hit || !(count.attempts & 31) || calls != count.domCalls) running = task.running();
        }
        cb.onProgress(count);
        return next;
    };

#ifdef __EMSCRIPTEN__
    return workerLoop(seed, attemptBudget, callbacks);
#else
    const int count = attemptBudget ? std::min(threads, attemptBudget) : threads;
    if (count == 1) return workerLoop(seed, attemptBudget, callbacks);

    std::atomic<bool> done{false}, failed{false};
    std::mutex mutex;
    Progress total{};
    auto onHit = [&](Result &hit) {
        std::lock_guard<std::mutex> lock(mutex);
        if (done.load()) return false;
        if (callbacks.onHit(hit)) return true;
        done.store(true);
        return false;
    };
    auto running = [&] {
        if (done.load(std::memory_order_relaxed)) return false;
        if (callbacks.keepRunning()) return true;
        done.store(true);
        return false;
    };
    auto run = [&](int id, U128 initial) {
        try {
            const int quota = attemptBudget / count + (id < attemptBudget % count);
            Progress reported{};
            auto report = [&](const Progress &p) {
                std::lock_guard<std::mutex> lock(mutex);
                total.attempts += p.attempts - reported.attempts;
                total.domCalls += p.domCalls - reported.domCalls;
                reported = p;
                callbacks.onProgress(total);
            };
            workerLoop(initial, quota, {onHit, running, report});
        } catch (...) {
            failed.store(true);
            done.store(true);
        }
    };

    Random seeder(seed.lo, seed.hi);
    const U128 first{seeder.next(), seeder.next()};
    std::unique_ptr<std::thread[]> workers(new std::thread[count - 1]);
    int launched = 0;
    try {
        for (int id = 1; id < count; ++id) {
            const U128 initial{seeder.next(), seeder.next()};
            if (done.load()) continue;
            workers[launched] = std::thread(run, id, initial);
            ++launched;
        }
        if (!done.load()) run(0, first);
    } catch (...) {
        failed.store(true);
        done.store(true);
    }
    for (int i = 0; i < launched; ++i) workers[i].join();
    assert_(!failed.load(), "并行找盘线程启动或执行失败");
    return {seeder.next(), seeder.next()};
#endif
}

} // 命名空间 mss::thrp
