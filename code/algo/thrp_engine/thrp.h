#pragma once

#include "algo/zini_engine/base/move.h"
#include "algo/thrp_engine/bruteforce/bruteforce.h"
#include "algo/thrp_engine/move_proof/move_proof.h"
#include "algo/thrp_engine/strategy/java_safe_eff/java_safe_eff.h"
#include "algo/thrp_engine/strategy/network/network.h"
#include "core/cancellation.h"
#include "core/datastructure/optional.h"
#include "core/datastructure/vector.h"
#include "game/position.h"

namespace mss {

// 概率分析后依次尝试局部证优、孤岛证优、暴力接管和所选后备策略。
struct ThrP {
    // 已发布的结果自持全部数据，可独立复制和读取。只有 engine 选中的策略有结果。
    struct Result {
        enum class Engine { None = 0, MoveProof = 1, BruteForce = 2, JavaSafeEff = 3, Network = 4, WinRate = 5 };

        Engine engine;
        bool outOfRange; // 证优未给出招法，暴力未接管且没有适用的后备策略。
        optional<thrp::MoveProof::Result> moveProof;
        optional<thrp::BruteForce::Result> bruteForce;
        optional<thrp::JavaSafeEff::Result> javaSafeEff;
        optional<thrp::Network::Result> network;
        zini::Move winRate; // 自定义盘无必安招时的胜率推荐。

        Result() : engine(Engine::None), outOfRange(false) {}

        // 有推荐时覆写 move。暴力证明无达标雷图时保留 BruteForce 结果，返回 false。
        bool recommendation(zini::Move &move) const;
    };

    struct Config {
        enum class Fallback { None, Network, JavaSafeEff };

        optional<thrp::BruteForce::Config> exact; // 为空时关闭暴力接管。
        struct Network {
            thrp::Network::Config policy;
            WinRate::Config winRate; // 自定义盘没有必安招时使用。
        };

        Config(const optional<thrp::BruteForce::Config> &brute) : exact(brute) {}
        Config(const optional<thrp::BruteForce::Config> &brute, const Network &strategy) : exact(brute), network(strategy) {}
        Config(const optional<thrp::BruteForce::Config> &brute, const thrp::JavaSafeEff::Config &strategy)
            : exact(brute), javaSafeEff(strategy) {}
        Fallback fallback() const;

      private:
        friend struct ThrP;
        optional<Network> network;
        optional<thrp::JavaSafeEff::Config> javaSafeEff;
    };

    // recommend、prepare 和 start 在暴力证明零达标时直接结束，禁止回退。分析结果保留 BruteForce。
    // recommend 和 prepare 使用 solve。存在达标雷图但首批完成前用尽 queryLimit 时，必须走配置的后备策略。
    // 网络后备须传入已加载的模型，标准初级按 None 处理。
    bool recommend(Position::State &position, Position::Pool &positions, const Config &config, zini::Move &move,
                   const thrp::NetworkType::Model *model);

    // 结束旧搜索并覆写 result。requested 为空时自动选招，否则只评估指定格的单开和双击。
    // 指定格须在盘内且互异，跳过前置证优。网络仍按全盘存活招数判定唯一招。
    void start(Position::State &position, Position::Pool &positions, const Config &config, const thrp::NetworkType::Model *model,
               const vector<int> &requested, thrp::BruteForce::Pool &search, Result &result);
    template <class KeepRunning>
    bool start(Position::State &position, Position::Pool &positions, const Config &config, const thrp::NetworkType::Model *model,
               const vector<int> &requested, thrp::BruteForce::Pool &search, Result &result, KeepRunning &&keepRunning) {
        if (!keepRunning()) return false;
        Cancellation task(keepRunning);
        start(position, positions, config, model, requested, search, result);
        return !task.cancelled();
    }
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
    // 外部评分与 decision.prepared.input.moves 一一对应。无需原局面，取消时不发布推荐。
    void finish(const thrp::Network::Decision &decision, const thrp::NetworkType::Prediction &prediction, Result &result);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    // 只求推荐时 result 为空，直接返回选中的招。没有推荐时 cell 为 -1。
    template <class RunNetwork>
    zini::Move analyze(Position::State &position, Position::Pool &positions, const Config &config, const vector<int> &requested,
                       thrp::BruteForce::Pool *search, Result *result, RunNetwork runNetwork);
};

} // 命名空间 mss
