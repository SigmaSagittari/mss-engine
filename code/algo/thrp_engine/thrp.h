#pragma once

#include "core/cancellation.h"

#include "algo/thrp_engine/base/move.h"
#include "algo/thrp_engine/bruteforce/bruteforce.h"
#include "algo/thrp_engine/move_proof/move_proof.h"
#include "algo/thrp_engine/strategy/java_safe_eff/java_safe_eff.h"
#include "algo/thrp_engine/strategy/network/network.h"
#include "core/datastructure/optional.h"
#include "core/datastructure/span.h"
#include "core/datastructure/vector.h"
#include "game/position.h"

namespace mss {

// 概率分析后依次尝试局部证优、孤岛证优、暴力接管和所选后备策略。
struct ThrP {
    // 已发布的结果自持全部数据，可独立复制和读取。engine 指定唯一有值项，None 时四项均为空。
    struct Result {
        enum class Engine { None = 0, MoveProof = 1, BruteForce = 2, JavaSafeEff = 3, Network = 4 };

        Engine engine;
        optional<thrp::MoveProof::Result> moveProof;
        optional<thrp::BruteForce::Result> bruteForce;
        optional<thrp::JavaSafeEff::Result> javaSafeEff;
        optional<thrp::Network::Result> network;

        Result() : engine(Engine::None) {}

        // 有推荐时覆写 move。暴力证明无达标雷图时保留 BruteForce 结果，返回 false。
        bool recommendation(thrp::Move &move) const;
    };

    struct Config {
        enum class Fallback { None, Network, JavaSafeEff };

        optional<thrp::BruteForce::Config> exact; // 为空时关闭暴力接管。

        Config() = default; // 无后备策略。
        Config(const thrp::Network::Config &config) : network(config) {}
        Config(const thrp::JavaSafeEff::Config &config) : javaSafeEff(config) {}
        Fallback fallback() const;

      private:
        friend struct ThrP;
        optional<thrp::Network::Config> network;
        optional<thrp::JavaSafeEff::Config> javaSafeEff;
    };

    // recommend、prepare 和 start 在暴力证明零达标时直接结束，禁止回退。分析结果保留 BruteForce。
    // recommend 和 prepare 使用 solve。存在达标雷图但首批完成前用尽 queryLimit 时，必须走配置的后备策略。
    // 网络后备须使用带模型的重载，模型规格须匹配且已加载权重。无推荐返回 false。
    bool recommend(Position::State &position, Position::Pool &positions, const Config &config, thrp::Move &move);
    bool recommend(Position::State &position, Position::Pool &positions, const Config &config, const thrp::Network::Model &model,
                   thrp::Move &move);

    // 结束旧搜索并覆写 result。暴力接管先收集雷图，后续由 advance 推进。需要网络时同步推理。
    // requested 为空时自动分析。非空时须为互异盘内格号，跳过 MoveProof，
    // 直接交给暴力搜索，仅评估这些格上的合法单开和双击。
    void start(Position::State &position, Position::Pool &positions, const Config &config,
               const vector<probability::ObservedBoard::CellId> &requested, thrp::BruteForce::Pool &search, Result &result);
    template <class KeepRunning>
    bool start(Position::State &position, Position::Pool &positions, const Config &config,
               const vector<probability::ObservedBoard::CellId> &requested, thrp::BruteForce::Pool &search, Result &result, KeepRunning &&keepRunning) {
        if (!keepRunning()) return false;
        Cancellation task(keepRunning);
        start(position, positions, config, requested, search, result);
        return !task.cancelled();
    }
    void start(Position::State &position, Position::Pool &positions, const Config &config, const thrp::Network::Model &model,
               const vector<probability::ObservedBoard::CellId> &requested, thrp::BruteForce::Pool &search, Result &result);
    template <class KeepRunning>
    bool start(Position::State &position, Position::Pool &positions, const Config &config, const thrp::Network::Model &model,
               const vector<probability::ObservedBoard::CellId> &requested, thrp::BruteForce::Pool &search, Result &result, KeepRunning &&keepRunning) {
        if (!keepRunning()) return false;
        Cancellation task(keepRunning);
        start(position, positions, config, model, requested, search, result);
        return !task.cancelled();
    }
    // 效率复盘自动分析，网络评分额外保留通过存活校验的玩家实招。
    void start(Position::State &position, Position::Pool &positions, const Config &config, const thrp::Move &played,
               const thrp::Network::Model &model, thrp::BruteForce::Pool &search, Result &result);
    // 仅在 result.engine == Result::Engine::BruteForce 且 search.searching() 时按本批新增查询额度推进，覆写 result。
    void advance(unsigned long long queryBudget, thrp::BruteForce::Pool &search, Result &result);
    template <class KeepRunning>
    bool advance(unsigned long long queryBudget, thrp::BruteForce::Pool &search, Result &result, KeepRunning &&keepRunning) {
        if (!keepRunning()) return false;
        Cancellation task(keepRunning);
        advance(queryBudget, search, result);
        return !task.cancelled();
    }

    // 覆写两个输出。只有至少两个候选通过精确存活校验时才返回 true，交付 decision，result 为空。
    // 返回 false 时 result 已定，含无招情形。唯一存活候选归 MoveProof。
    bool prepare(Position::State &position, Position::Pool &positions, const Config &config, thrp::Network::Decision &decision,
                 Result &result);
    // scores 与 decision.moves 一一对应。覆写为 Network 结果，无需原局面。
    void finish(const thrp::Network::Decision &decision, span<const float> scores, Result &result);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    bool dispatch(Position::State &position, Position::Pool &positions, const Config &config, const thrp::Network::Model *model,
                  const vector<int> &requested, thrp::BruteForce::Pool *search, thrp::Network::Decision &decision,
                  thrp::Move *move, Result *result, const thrp::Move *played = nullptr);
};

} // 命名空间 mss
