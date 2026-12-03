#pragma once

#include "algo/winrate_engine/bruteforce/bruteforce.h"
#include "algo/winrate_engine/strategy/anytime_search/anytime_search.h"
#include "algo/winrate_engine/winrate_result.h"
#include "core/datastructure/flat_hashtable.h"
#include "core/datastructure/optional.h"

namespace mss {

// 统一协调必安、精确接管和猜测策略，调用方持有续搜存储及结果。
struct WinRate {
    using Result = winrate::WinRateResult;

    struct Config {
        optional<winrate::AnytimeSearch::Config> anytime; // 为空时按 LowRisk 推荐。
        optional<winrate::BruteForce::Config> exact; // 为空时关闭精确接管。
    };

    struct Pool {
        winrate::AnytimeSearch::Pool anytime;
        FlatHashTable<U128, probability::ObservedBoard::CellId, U128Hash> recommendations;

        // 活动搜索用开始时的 positions 清池。已发布结果可继续读取。
        void clear(Position::Pool &positions);
    };

    // 覆写推荐格。Anytime 确认的必雷写回局面。
    // 实际走 Anytime 单次推荐时，须配置它的 recommendationBudget。
    void recommend(Position::State &position, Position::Pool &positions, const Config &config,
                   vector<probability::ObservedBoard::CellId> &recommendations);
    // 命中时直接返回旧推荐。调用前 pool 须没有活动续搜。
    void recommendCached(Position::State &position, Position::Pool &positions, const Config &config,
                         Pool &pool, vector<probability::ObservedBoard::CellId> &recommendations);

    // requested 为空时自动选招。非空时必须是互异未揭格。
    // 有必安时先交付全部必安，否则指定格中有确定雷时返回 TargetMine。
    // 覆写 result。续搜期间须使用同一组 position、positions、pool 和 result。
    void start(Position::State &position, Position::Pool &positions, const Config &config,
               const vector<probability::ObservedBoard::CellId> &requested, Pool &pool, Result &result);
    // nodeBudget 是本批新增搜索额度，0 保留已有结果。仍按整子局面扣费。
    void advance(Position::State &position, Position::Pool &positions, long long nodeBudget, Pool &pool, Result &result);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    bool recommendAfterBasic(Position::State &position, Position::Pool &positions, const Config &config,
                             vector<probability::ObservedBoard::CellId> &recommendations);
};

} // 命名空间 mss
