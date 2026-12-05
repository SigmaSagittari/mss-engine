#pragma once

#include "algo/thrp_engine/board.h"
#include "algo/thrp_engine/bruteforce/layout_filter/layout_filter.h"
#include "algo/thrp_engine/bruteforce/scoring.h"
#include "algo/thrp_engine/move.h"
#include "core/datastructure/span.h"
#include "core/datastructure/vector.h"
#include "core/datastructure/vector_pool.h"
#include "game/position.h"

#include <functional>

namespace mss::thrp {

// 筛出可达到目标 ThrP 的雷图，在这些雷图上求共享策略并评估首招。
struct Strategy {
    struct Config {
        LayoutFilter::Config filter;
        Scoring::Config::Mode mode;
        unsigned long long queryLimit; // 所有首招共享的首次余击查询上限，0 表示不允许新增查询。
    };

    struct Progress {
        enum class Phase { Filtering, Search };

        Phase phase;
        LayoutFilter::Progress filtered; // 筛选阶段的当前统计，搜索阶段沿用筛选结束时的统计。
        unsigned long long queries; // 搜索阶段累计占用的首次余击查询数，筛选时为 0。
    };

    struct Result {
        struct Ratio {
            // 逐盘最高 ThrP 的既约比，原分子为 3BV，原分母为已付点击加根最少余击。
            int numerator;
            int denominator; // 零击结算时为 0。
            // 来自所属 Result 的 winsByExtraClicks，第 i 项为比逐盘最少总击多付 i 击的达标局数。
            // 结果被覆写、销毁或对应段被截断后失效。
            vectorPool<int>::vector won;
            int discarded; // 已纳入完成评估、但该策略未使其达标的摆法数。
            int unsearched; // 尚未纳入完成评估的摆法数。
        };

        struct Evaluation {
            Move move;
            long double scoreSum; // 最后一个已完成批次的评分总和，未除以摆法数。
            int completed; // 最后一个已完成批次纳入的摆法数，含未达标者。
            int won; // 其中按当前策略达标的摆法数。
            bool reachedUpperBound; // 已达到搜索的评分上界，计算上界时可扣除互斥摆法的分数。中断时为假。
            vectorPool<Ratio>::vector distribution; // 来自所属 Result 的 distributions，重新求解或销毁后失效。

            Evaluation(const Move &move)
                : move(move), scoreSum(0), completed(0), won(0), reachedUpperBound(false), distribution{} {}
        };

        // 普通搜索无招法时仍可返回一条空动作记录，用来呈现已经完成的盘面或部分搜索结果。
        vector<Evaluation> evaluations;
        vectorPool<Ratio> distributions;
        vectorPool<int> winsByExtraClicks;
        unsigned long long eligible; // 能达到门槛的雷图数。
        unsigned long long domCalls; // 逐盘筛选中进入精确余击求解的次数。
        unsigned long long nodes; // 联合筛选处理的中间状态数，改走逐盘时仍计入。
        unsigned long long queries; // 各首招共享缓存中的首次余击查询次数，含直接记入的已知精确值。
        bool exhausted; // 至少有一项评估因还需新查询且额度已用完而中断。

        Result() : eligible(0), domCalls(0), nodes(0), queries(0), exhausted(false) {}

        // 保留首项的招法（包括空招）。没有评估记录时返回空招。
        Move move() const { return evaluations.size ? evaluations[0].move : Move{}; }
    };

    // position 须有解且不超过 512 格。flags 为玩家实旗，spent 为已付点击。
    // 额度用尽时保留已完成批次。输入和回调借用至返回。
    // 同一线程的筛选回调不得开始任何位宽的筛选；搜索回调不得再次调用同位宽的 solve。
    Result solve(const Position::State &position, const DynamicBitset &flags, int spent, const Config &config,
                 const std::function<void(const Progress &)> &progress = {});

    // 只从已给定的首招出发评估策略。空招时自动选招。
    Result solve(const Position::State &position, const DynamicBitset &flags, int spent, const Move &fixed,
                 const Config &config, const std::function<void(const Progress &)> &progress = {});

    // 评估指定格号上的各招。空列表时自动选招。
    Result solve(const Position::State &position, const DynamicBitset &flags, int spent, const vector<int> &requested,
                 const Config &config, const std::function<void(const Progress &)> &progress = {});

  private:
    template <int Words> struct Workspace;
    template <int Words> Workspace<Words> &getWorkspace();
    template <int Words, typename Score> struct Search;
    Result solveRoot(const Position::State &position, const DynamicBitset &flags, int spent, const Move &fixed,
                     span<const int> requested, const Config &config, const std::function<void(const Progress &)> &progress);
    template <int Words> Result solveSized(const Position::State &position, const DynamicBitset &flags, int spent, const Move &fixed,
                                           span<const int> requested, const Config &config, const std::function<void(const Progress &)> &progress);
    template <int Words, typename Score>
    void solveScored(const Board::Geometry<Words> &geometry, const BoardState<Words> &boardState, int spent,
                     const vector<LayoutFilter::Layout<Words>> &layouts, const Move &fixed, span<const int> requested, const Config &config,
                     const std::function<void(const unsigned long long &)> &progress, Result &result);
};

} // 命名空间 mss::thrp
