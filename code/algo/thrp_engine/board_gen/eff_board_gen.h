#pragma once

#include "algo/cancellation.h"
#include "algo/thrp_engine/base/ratio.h"
#include "core/datastructure/grid.h"
#include "core/datastructure/hash.h"
#include "core/datastructure/vector.h"

namespace mss::thrp {

struct EffBoardGen {
    struct Config {
        Ratio target;       // 有限正比值，例如 160% 写作 Ratio(160, 100)。
        int extraClicks;      // 非负，零关闭精确复核，正数为复核允许超过预算的击数。
    };

    struct Estimate {
        int threeBV;
        int clicks; // 空盘打完的可实现上界，含插旗与双击。
    };

    struct Progress {
        long long attempts;
        long long domCalls;
        U128 nextSeed;
    };

    struct Result {
        bool found;
        Grid<char> mines;    // 命中时为 0/1 雷图，中止时为空。
        vector<int> opening; // 最大零区的行优先格号，并列取起点格号最小的区域。
        U128 seed;           // 最后一次抽盘的种子。
        U128 nextSeed;       // 续搜的起始种子。
        long long attempts;
        long long domCalls;

        Result() : found(false), seed{}, nextSeed{}, attempts(0), domCalls(0) {}
    };

    // 对正尺寸的 0/1 雷图按八种扫描顺序模拟，严格超过目标即停止。无零区时逐格单开。
    Estimate estimate(const Grid<char> &mines, Ratio target);

    // 正尺寸，雷数非负且小于格数。每次拒绝后回调，返回 false 中止。命中含恰好达到门槛。
    template <typename Callback>
    bool find(int rows, int cols, int mines, U128 seed, const Config &config, Result &result, Callback &&onProgress) {
        prepareFind(rows, cols, mines, seed, config, result);
        while (!tryOnce(mines, config, result)) {
            if (!onProgress(Progress{result.attempts, result.domCalls, result.nextSeed})) {
                Grid<char>().swap(result.mines);
                return false;
            }
        }
        return true;
    }

    // 找盘连续运行。每盘保留原进度回调，轻量估算每 32 盘检查取消，精确复核后立即检查。
    template <class Callback, class KeepRunning>
    bool find(int rows, int cols, int mines, U128 seed, const Config &config, Result &result,
              Callback &&onProgress, KeepRunning &&keepRunning) {
        Cancellation task(keepRunning);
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

  private:
    struct Workspace;
    Workspace &getWorkspace();
    void prepareFind(int rows, int cols, int mines, U128 seed, const Config &config, Result &result);
    bool tryOnce(int mines, const Config &config, Result &result);
    void prepare(int rows, int cols, Ratio target);
    template <class Layout>
    int measure(const Grid<char> &mines, Layout &layout);
    template <bool identity, class Layout>
    int simulate(Layout &layout, int direction, int threeBV);
};

} // 命名空间 mss::thrp
