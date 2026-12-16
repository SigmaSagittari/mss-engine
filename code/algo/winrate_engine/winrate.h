#pragma once

#include "core/cancellation.h"

#include "algo/winrate_engine/bruteforce/bruteforce.h"
#include "algo/winrate_engine/safe.h"
#include "algo/winrate_engine/strategy/anytime_search/anytime_search.h"
#include "algo/winrate_engine/strategy/lowrisk/lowrisk.h"
#include "core/datastructure/flat_hashtable.h"
#include "core/datastructure/optional.h"

namespace mss {

// 统一协调必安、精确接管和猜测策略，调用方持有续搜存储及结果。
struct WinRate {
    // 已发布的结果自持全部数据，可独立复制和读取。
    // engine 指定唯一有值的结果。None 表示无可分析的操作，四项均为空。
    struct Result {
        enum class Engine { None = 0, Safe = 1, LowRisk = 2, Anytime = 3, BruteForce = 4 };

        Engine engine;
        optional<winrate::Safe::Result> safe;
        optional<winrate::LowRisk::Result> lowRisk;
        optional<winrate::BruteForce::Result> bruteForce;
        optional<winrate::AnytimeSearch::Result> anytime;

        Result() : engine(Engine::None) {}

        // 覆写为当前已发布的推荐格。必安时返回全部必安格，猜测时最多一格，无推荐时清空。
        void recommendations(vector<probability::ObservedBoard::CellId> &cells) const;
    };

    struct Config {
        optional<winrate::AnytimeSearch::Config> anytime; // 为空时按 LowRisk 推荐。
        optional<winrate::BruteForce::Config> exact; // 为空时关闭精确接管。

        void hash(U128Hasher &hasher) const;
    };

    // 可跨局面复用，独立于每次续搜的树。
    using RecommendationCache = FlatHashTable<U128, probability::ObservedBoard::CellId, U128Hash>;

    // 覆写推荐格。无必安时先将概率必雷写回局面，再分派策略。
    // 实际走 Anytime 单次推荐时，须配置它的 recommendationBudget。
    void recommend(Position::State &position, Position::Pool &positions, const Config &config,
                   vector<probability::ObservedBoard::CellId> &recommendations);
    // 确雷写回后查缓存，缓存不持有续搜状态。
    void recommendCached(Position::State &position, Position::Pool &positions, const Config &config,
                         RecommendationCache &cache, vector<probability::ObservedBoard::CellId> &recommendations);

    // requested 为空时自动选招。非空时必须是互异未揭格。
    // 有必安时先交付全部必安，否则指定的确定雷按零分列出，不参与推荐。
    // 开始猜测前写回概率必雷，不修改玩家旗或已用击数。覆写 result。续搜期间须使用同一组 position、positions、search 和 result。
    void start(Position::State &position, Position::Pool &positions, const Config &config,
               const vector<probability::ObservedBoard::CellId> &requested, winrate::AnytimeSearch::Pool &search, Result &result);
    template <class KeepRunning>
    bool start(Position::State &position, Position::Pool &positions, const Config &config,
               const vector<probability::ObservedBoard::CellId> &requested, winrate::AnytimeSearch::Pool &search, Result &result, KeepRunning &&keepRunning) {
        if (!keepRunning()) return false;
        Cancellation task(keepRunning);
        start(position, positions, config, requested, search, result);
        return !task.cancelled();
    }
    // nodeBudget 是本批新增搜索额度，0 保留已有结果。仍按整子局面扣费。
    void advance(Position::State &position, Position::Pool &positions, long long nodeBudget, winrate::AnytimeSearch::Pool &search, Result &result);
    template <class KeepRunning>
    bool advance(Position::State &position, Position::Pool &positions, long long nodeBudget, winrate::AnytimeSearch::Pool &search, Result &result, KeepRunning &&keepRunning) {
        if (!keepRunning()) return false;
        Cancellation task(keepRunning);
        advance(position, positions, nodeBudget, search, result);
        return !task.cancelled();
    }

  private:
    struct Workspace;
    Workspace &getWorkspace();
    Result::Engine selectGuess(Position::State &position, Position::Pool &positions, const Config &config);
    void recommend(Position::State &position, Position::Pool &positions, const Config &config,
                   RecommendationCache *cache, vector<probability::ObservedBoard::CellId> &recommendations);
};

} // 命名空间 mss
