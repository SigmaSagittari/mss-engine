#pragma once

#include "algo/thrp_engine/board_gen/board_estimate.h"
#include "algo/thrp_engine/board_gen/eff_board_type.h"
#include "core/cancellation.h"

namespace mss::thrp {

// 效率盘生成器（基于拒绝采样）：随机发盘并筛选出真实效率达到指定门槛的雷图。
// 内部按规格自动分流：初级（9×9/10）、中级（16×16/40，>=160%）、高级（16×30/99，>=130%）走各自的位图快速通道，
// 其余自定义规格走通用 8 方向估算（BoardEstimate）加精确 DOM 复核。
struct EffBoardGen {
    struct Config {
        Ratio target;      // 目标效率门槛（有限正比值，例如 160% 写作 Ratio(160, 100)）。
        bool verifyDom;    // 是否允许调用精确 DOM 复核候选盘；关闭时只接受贪心/局部改进已证明达标的盘。
        int genericMargin; // 自定义盘开启精确复核时，估算最多超出预算多少击仍送 DOM（标准难度使用各自内置规则）。
    };

    using Estimate = BoardEstimate::Result;
    using Result = EffBoardResult;

    struct Progress {
        long long attempts; // 已尝试的自然盘总数。
        long long domCalls; // 已调用精确 DOM 复核的次数。
    };

    // 对给定 0/1 雷图做 8 方向贪心估算，返回 3BV 与击数上界（供神经网络训练采样使用，严格超过 target 即停）。
    Estimate estimate(const Grid<char> &mines, Ratio target);

    // 从 seed 出发不断随机发盘，直到找到一张效率 >= config.target 的盘并写入 result。
    // rows、cols 须为正数，0 <= mines < rows * cols。
    // 每淘汰一盘调用一次 onProgress，回调返回 false 时中止搜索并清空 result.mines，返回 false。
    template <typename Callback>
    bool find(int rows, int cols, int mines, U128 seed, const Config &config, Result &result, Callback &&onProgress) {
        prepareFind(rows, cols, mines, seed, config, result);
        while (!tryOnce(rows, cols, mines, config, result)) {
            if (!onProgress(Progress{result.attempts, result.domCalls})) {
                Grid<char>().swap(result.mines);
                result.opening.clear();
                return false;
            }
        }
        return true;
    }

    // 带协作取消的找盘版本：轻量估算阶段每 32 盘查询一次 keepRunning，进入精确 DOM 时可中途打断。
    // 若在 DOM 复核中途被取消，会自动回退 nextSeed 与 attempts，保证下次续搜不会跳过该盘。
    template <class Callback, class KeepRunning>
    bool find(int rows, int cols, int mines, U128 seed, const Config &config, Result &result,
              Callback &&onProgress, KeepRunning &&keepRunning) {
        Cancellation task(keepRunning);
        if (!task.running()) {
            prepareFind(rows, cols, mines, seed, config, result);
            Grid<char>().swap(result.mines);
            return false;
        }
        long long calls = 0;
        return find(rows, cols, mines, seed, config, result, [&](const Progress &p) {
            if (calls != p.domCalls && task.cancelled()) {
                // 复核中断时不能跳过尚未判定的盘面。
                result.nextSeed = result.seed;
                --result.attempts;
                return false;
            }
            if (!onProgress(p)) return false;
            if ((p.attempts & 31) && calls == p.domCalls) return true;
            calls = p.domCalls;
            return keepRunning();
        });
    }

#ifndef __EMSCRIPTEN__
    // 原生多线程找盘（Wasm 不编入）：最多启动 threads 个线程并发搜索，返回最先命中的盘并等待全部线程安全退出。
    // - attemptBudget：本批总尝试上限，0 表示不限直到命中或取消。
    // - keepRunning 可能被多个工作线程并发调用；onProgress 已在内部加锁串行调用。
    // 注意：多线程只保证保存下一批的起始种子，不保证与单线程产生相同的命中顺序。
    bool findParallel(int rows, int cols, int mines, U128 seed, const Config &config, Result &result,
                      int threads, int attemptBudget, const std::function<void(const Progress &)> &onProgress,
                      const std::function<bool()> &keepRunning);
#endif

  private:
    void prepareFind(int rows, int cols, int mines, U128 seed, const Config &config, Result &result);
    bool tryOnce(int rows, int cols, int mines, const Config &config, Result &result);
};

} // 命名空间 mss::thrp
