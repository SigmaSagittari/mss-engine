#pragma once

#include "core/cancellation.h"

#include "algo/zini_engine/base/move.h"
#include "algo/zini_engine/base/ratio.h"
#include "algo/zini_engine/base/scoring.h"
#include "core/datastructure/span.h"
#include "core/datastructure/vector.h"
#include "core/datastructure/vector_pool.h"
#include "game/position.h"

namespace mss::thrp {

struct BruteForce {
    struct Config {
        zini::Scoring::Config scoring;
        zini::Ratio minThrP;
        int jointLimit;                      // 根筛相容摆法上限，含端点。
        unsigned long long jointMemoryBytes; // 联合筛选的动态存储上限，单位为字节。
        unsigned long long queryLimit;       // solve 的单次查询额度，0 表示搜完。分批分析由 advance 给额度。
    };

    struct Result {
        enum class Completion { Partial, Finished };

        struct Distribution {
            zini::Ratio ratio;
            vectorPool<int>::vector won; // 属于本结果的 winsByExtraClicks，按额外击数统计胜局。
            int discarded, unsearched;
        };

        struct Move {
            zini::Move move;
            long double score; // 按 totalLayouts 平均的期望分，未达标雷图计 0。
            int completed, won;
            bool reachedUpperBound;
            vectorPool<Distribution>::vector distribution; // 属于本结果的 distributions。

            // 同一局面、配置和批次下的 log2 分差。两招均为零时平分，单方为零时分差无穷。
            long double logDifference(const Move &other) const;

          private:
            friend struct BruteForce;
            std::uint64_t lo, hi;
        };

        zini::Scoring::Config scoring;
        zini::Ratio minThrP;
        Completion completion;
        unsigned long long totalLayouts;    // 全部相容雷图数，作为评分分母。
        unsigned long long eligibleLayouts; // 达标的相容雷图数，收集完成后才发布。
        unsigned long long rootDomCalls;    // 根节点筛选调用精确 DOM 的次数。
        unsigned long long queries;         // 累计首次查询的雷图与观测组合数，含方案表直接证出的余击。
        vector<Move> moves;
        vectorPool<Distribution> distributions;
        vectorPool<int> winsByExtraClicks;
        int recommended; // moves 中的下标，无推荐时为 -1。

        Result()
            : scoring{}, completion(Completion::Finished), totalLayouts(0), eligibleLayouts(0), rootDomCalls(0), queries(0), recommended(-1) {}
    };

    // 独占已收集的雷图和续搜状态，开始新搜索或清池不影响已发布的快照。
    struct Pool {
        Pool() : search(nullptr), scoring{}, totalLayouts(0), rootDomCalls(0) {}
        Pool(const Pool &) = delete;
        Pool &operator=(const Pool &) = delete;
        ~Pool();
        void clear();
        bool searching() const;

      private:
        friend struct BruteForce;
        struct Search;
        Search *search; // 池独占搜索存储，析构时释放。
        // 零达标时供 advance 重发评分规则和根筛统计。
        zini::Scoring::Config scoring;
        zini::Ratio minThrP;
        unsigned long long totalLayouts, rootDomCalls;
    };

    // 合法数超过 jointLimit 时不接管。范围内优先联合筛选，零门槛计算全部相容雷图的 DOM。
    // 不分配联合筛选内存或预算不足时逐盘计算，取消时直接停止。
    // solve 和 start 均覆写 result。收集完成且 eligibleLayouts == 0 时均返回 true，禁止回退。
    // 此时结果为 Finished、空 moves 和 recommended == -1。

    // solve 和 start 的 requested 为空时自动选根招。非空时须为互异盘内格号，
    // 只评估目标格或双击中心在列表内的合法招法。
    // solve 返回是否采用暴力结果。存在达标雷图时，至少完成一批并发布推荐才返回 true。
    // 首批完成前耗尽 queryLimit 时返回 false，保留 Partial、eligibleLayouts > 0、recommended == -1，须回退。
    bool solve(Position::State &position, Position::Pool &positions, const vector<probability::ObservedBoard::CellId> &requested,
               const Config &config, Result &result);
    template <class KeepRunning>
    bool solve(Position::State &position, Position::Pool &positions, const vector<probability::ObservedBoard::CellId> &requested,
               const Config &config, Result &result, KeepRunning &&keepRunning) {
        if (!keepRunning()) return false;
        Cancellation task(keepRunning);
        const bool accepted = solve(position, positions, requested, config, result);
        return accepted && !task.cancelled();
    }
    // start 清池，完成雷图收集即返回 true。后续搜索由 advance 推进，返回后不再借用局面及其池。
    bool start(Position::State &position, Position::Pool &positions, const vector<probability::ObservedBoard::CellId> &requested,
               const Config &config, Pool &pool, Result &result);
    template <class KeepRunning>
    bool start(Position::State &position, Position::Pool &positions, const vector<probability::ObservedBoard::CellId> &requested,
               const Config &config, Pool &pool, Result &result, KeepRunning &&keepRunning) {
        if (!keepRunning()) return false;
        Cancellation task(keepRunning);
        const bool accepted = start(position, positions, requested, config, pool, result);
        return accepted && !task.cancelled();
    }
    // 直接评估当前局面的完整合法招法，双击保留原始插拔旗掩码。空列表自动选招。
    bool startMoves(Position::State &position, Position::Pool &positions, span<const zini::Move> requested,
                    const Config &config, Pool &pool, Result &result);
    // 复算同一局面的指定招时，最多推进到原搜索已发布的雷图批次。
    void advanceTo(unsigned long long queryBudget, int completed, Pool &pool, Result &result);
    // queryBudget 是本批新增查询额度，0 不推进。覆写 result。
    void advance(unsigned long long queryBudget, Pool &pool, Result &result);
    template <class KeepRunning>
    bool advance(unsigned long long queryBudget, Pool &pool, Result &result, KeepRunning &&keepRunning) {
        if (!keepRunning()) return false;
        Cancellation task(keepRunning);
        advance(queryBudget, pool, result);
        return !task.cancelled();
    }

  private:
    struct Fixed;
    struct Workspace;
    Workspace &getWorkspace();
    void startMoves(Pool::Search &search, span<const zini::Move> requested);
    bool initialize(Position::State &position, Position::Pool &positions, const Config &config, Pool &pool, Result &result);
    bool collect(Pool &pool, Position::State &position, Position::Pool &positions, const Config &config, Result &result);
    void retain(Pool::Search &search, const Grid<char> &mines, int threeBV, int minimum, int budget);
    void reduce(Pool::Search &search);
    bool same(const Pool::Search &search, int cell, int digit);
    template <bool Cancellable>
    void prepareActions(Cancellation *task, Pool::Search &s);
    template <bool Cancellable>
    void generate(Cancellation *task, Pool::Search &search);
    U128 identity(const Pool::Search &search, int id);
    void buildPlans(Pool::Search &search, int id);
    Fixed score(Pool::Search &search, int id, int clicks);
    template <class Plan>
    bool survives(const Pool::Search &search, const Plan &plan, int id);
    template <bool Cancellable>
    void extend(Cancellation *task, Pool::Search &search);
    Fixed discount(Pool::Search &search, mss::size_t first, int count, int &wins);
    template <bool Cancellable>
    void begin(Cancellation *task, Pool::Search &search, mss::size_t first, int count, Fixed need);
    void reveal(Pool::Search &search, int id);
    void undo(Pool::Search &search);
    template <bool Cancellable>
    void group(Cancellation *task, Pool::Search &search);
    void estimate(Pool::Search &search);
    template <bool Cancellable>
    bool tighten(Cancellation *task, Pool::Search &search, Grid<char> &mines, unsigned long long &remaining);
    void complete(Pool::Search &search);
    template <bool Cancellable>
    void branch(Cancellation *task, Pool::Search &search);
    void summarize(Pool::Search &search);
};

} // 命名空间 mss::thrp
