#pragma once

#include "algo/thrp_engine/strategy/network/network_cpu.h"
#include "algo/thrp_engine/strategy/network/network_prepare.h"
#include "algo/zini_engine/base/move.h"

namespace mss::thrp {

struct Network {
    struct Config {
        float manualLambda; // 中级传 0 自动估计，手动指定时取 [0.15, 1.20]。

        Config(float manualLambda) : manualLambda(manualLambda) {}
    };

    // 可独占移交给其他线程。需要推理时读取 prepared.input 和 lambda，不借用原局面或池。
    struct Decision {
        NetworkPrepare::Result prepared;
        float lambda; // 0 表示需要模型估计。

        Decision() : lambda(0) {}
        bool ready() const;
        void clear();
    };

    struct Result {
        enum class Status { Empty, UseWinRate, Unique, Scored, Cancelled };
        struct Score {
            zini::Move move;
            float score;
            bool safe;
            bool betterThan(const Score &other) const;
        };

        Status status;
        zini::Move unique;   // 仅 Unique 有效，全盘只有这一招。
        vector<Score> moves; // 仅 Scored 有效，按输入顺序排列。只求推荐时仅保留最佳招。
        int recommended;     // moves 中的下标，无评分时为 -1。
        float lambda;        // 实际斜率，未推理或外部只传回分数时为 0。

        Result() : status(Status::Empty), recommended(-1), lambda(0) {}
    };

    // 标准初级只走证优和暴力。以下入口要求盘面受支持，probability 来自同一局面和池。
    bool supports(int rows, int cols, int mines) const;

    // 同步推理。
    enum class Detail { Best, All };
    void solve(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
               const Config &config, const NetworkType::Model &model, Detail detail, Result &result);

    // 外部推理只处理 ready() 的决策，分数须与输入同序。其余决策可直接交给 finish，无需预测。
    void prepare(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                 const Config &config, Decision &decision);
    void finish(const Decision &decision, const NetworkType::Prediction *prediction, Detail detail, Result &result);

  private:
    enum class Board;
    Board board(int rows, int cols, int mines) const;
    struct Workspace;
    Workspace &getWorkspace();
};

} // 命名空间 mss::thrp
