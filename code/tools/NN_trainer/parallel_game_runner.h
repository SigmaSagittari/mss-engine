#pragma once

#include "infer_reservoir.h"
#include "core/datastructure/hash.h"

#include <functional>
#include <type_traits>
#include <variant>

namespace mss::nn_trainer {

struct ParallelGameRunner {
    struct Config {
        InferReservoir::Config inference;
        int workers;

        Config(const InferReservoir::Config &inference, int workers) : inference(inference), workers(workers) {}
    };

    struct FreshGames {
        int count;
        bool endgame; // 启用采样主盘的残局锁招。

        FreshGames(int count, bool endgame = false) : count(count), endgame(endgame) {}
    };

    struct Decision {
        int gameIndex;
        U128 gameSeed;
        const vector<thrp::Move> &candidates;
        const InferReservoir::Input &input; // 本次模型决策前的盘面。
        const vector<float> &logits;
        int chosen; // candidates 的零基下标。
    };

    struct GameResult {
        int gameIndex;
        U128 gameSeed;
        int bv;
        int paid;
        bool won;
    };

    // 跑满配置的新盘数，或逐个使用借用的全部回放种子。count 和 workers 为正。
    // callback 接收 const Decision & 或 const GameResult &，也可同时实现这两个重载。
    // 同局回调按发生顺序执行，不同局可并发调用同一个 callback，共享可变状态由调用者同步。
    // gameIndex 从零开始，回放时对应输入种子下标。
    // Decision 仅用于需要策略评分的步骤，含完整存活标记及原候选顺序的分数和已选下标。
    // 回调参数只在回调期间有效。策略、配置信息及种子在本次 run 期间保持不变，返回前等待全部回调结束。
    template <typename Callback>
    void run(const Policy &policy, const FreshGames &games, const Config &config, Callback &&callback);
    template <typename Callback>
    void run(const Policy &policy, const vector<U128> &gameSeeds, const Config &config, Callback &&callback);

  private:
    struct Replay {
        const vector<U128> &gameSeeds;
    };

    using Games = std::variant<FreshGames, Replay>;
    struct Run;
    struct Finished {};
    using Event = std::variant<Finished, Decision, GameResult>;

    // 每个工作线程启动时只调用一次 worker，逐局逐步的回调由 run 的模板调用。
    void runWorkers(const Policy &policy, const Games &games, const Config &config, bool reportDecisions, const std::function<void(Run &)> &worker);
    Event next(Run &run);
    template <typename Callback>
    void observe(const Policy &policy, const Games &games, const Config &config, Callback &callback);
    struct Workspace;
    Workspace &getWorkspace();
};

template <typename Callback>
void ParallelGameRunner::run(const Policy &policy, const FreshGames &games, const Config &config, Callback &&callback) {
    observe(policy, games, config, callback);
}

template <typename Callback>
void ParallelGameRunner::run(const Policy &policy, const vector<U128> &gameSeeds, const Config &config, Callback &&callback) {
    observe(policy, Replay{gameSeeds}, config, callback);
}

template <typename Callback>
void ParallelGameRunner::observe(const Policy &policy, const Games &games, const Config &config, Callback &callback) {
    constexpr bool decisions = std::is_invocable_v<Callback &, const Decision &>;
    constexpr bool results = std::is_invocable_v<Callback &, const GameResult &>;
    static_assert(decisions || results, "回调必须接收决策或对局结果");
    runWorkers(policy, games, config, decisions, [&](Run &run) {
        for (;;) {
            const Event event = next(run);
            if (std::holds_alternative<Finished>(event)) return;
            if constexpr (decisions) {
                if (const Decision *decision = std::get_if<Decision>(&event)) callback(*decision);
            }
            if constexpr (results) {
                if (const GameResult *game = std::get_if<GameResult>(&event)) callback(*game);
            }
        }
    });
}

} // 命名空间 mss::nn_trainer
