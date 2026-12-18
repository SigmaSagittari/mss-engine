#pragma once

#include "core/cancellation.h"

#include "algo/thrp_engine/thrp.h"
#include "algo/winrate_engine/winrate.h"
#include "game/game.h"

namespace mss {

// 按单开或双击逐手复盘。真实雷图只用于回放，候选分析只依据该手之前的可见局面。
struct Review {
    struct Action {
        enum class Kind { Open, Chord, Flag, Unflag };

        Kind kind;
        probability::ObservedBoard::CellId cell;
    };

    struct Frame {
        int first; // 折叠的插拔旗后缀起点，无折叠时等于 decision。
        int decision; // 单开或双击的原始下标。
        thrp::Move move; // 对应原始操作流的闭区间 [first, decision]。
    };

    enum class Grade { Opening, Great, Best, Good, Inaccurate, Mistake, Blunder, Unknown };

    enum class Difficulty { Beginner, Intermediate, Expert, Unsupported };
    Difficulty difficulty(int rows, int cols, int mines) const;

    struct Candidate {
        thrp::Move move;
        bool hasScore;
        double score; // 仅 hasScore 时读取，允许只有推荐的候选。
    };

    struct EfficiencyResult {
        struct Island {
            enum class Kind { None, Inside, Skipped };

            Kind kind;
            // Inside 时为岛内原最少击数、本手实耗、岛内剩余最少击数，损失为 spent + after - before。
            // Skipped 时只读 before，复盘内部按最优代价清岛后评估岛外招。None 时无孤岛数据。
            int before, spent, after;

            Island() : kind(Kind::None), before(0), spent(0), after(0) {}
        };

        ThrP::Result::Engine engine; // MoveProof、BruteForce、JavaSafeEff 或 Network，未调用引擎时为 None。
        Grade grade; // 首手 clicks() == 0 且全盘隐藏时直接判 Opening。
        thrp::Scoring::Config scoring; // 仅 BruteForce 使用。
        bool proved; // 玩家该手是否已证优。
        Island island;
        // Eff、Ceff 使用 log2 分差，网络使用输出分差，ThrP 和 ZiniMatch 使用达标概率差。孤岛击数损失单独见 island。
        bool hasLoss;
        double loss; // 仅 hasLoss 时读取。
        vector<Candidate> candidates;

        EfficiencyResult() : engine(ThrP::Result::Engine::None), grade(Grade::Unknown), scoring{}, proved(false), hasLoss(false), loss(0) {}
    };

    struct WinRateResult {
        WinRate::Result::Engine engine; // Safe、LowRisk、Anytime 或 BruteForce，未调用引擎时为 None。
        Grade grade;
        // 有必安格时，直接揭开的格中只要有非必安格，必判 Blunder。
        bool hasSafe;
        bool playedSafe;
        // 无必安格时按胜率引擎对比候选，loss 为最高分减玩家得分，仅在有可比分时读取。
        bool hasLoss;
        double loss; // 仅 hasLoss 时读取。
        vector<Candidate> candidates;

        WinRateResult() : engine(WinRate::Result::Engine::None), grade(Grade::Unknown), hasSafe(false), playedSafe(false), hasLoss(false), loss(0) {}
    };

    // 首帧从 Game(mines, config) 和 first = 0 开始，操作流须合法。
    // 单开前执行全部插拔旗，frame.first == frame.decision。
    // 双击前取紧邻双击的最长连续插拔旗后缀，要求各格均在中心八邻域内且每格至多改动一次，
    // 相对后缀开始时的实旗只向无旗格插旗、只从有旗格拔旗。更早的插拔旗先在 game 中执行。
    // 后缀按 forEachAdjacent 位序折入 frame.move 的 addFlags 和 removeFlags，暂不写入 game。
    // 返回 true 时 game 停在 frame.first 前供评分。仅余插拔旗时执行完毕返回 false。
    // 评分后 frame.move.apply(game) 与执行原操作流至 frame.decision 等价，下一帧从 frame.decision + 1 开始。
    bool next(Game &game, const vector<Action> &actions, int first, Frame &frame);

    // 每次仅评估当前局面的一手合法操作，保留对局和历史，仅允许分析缓存更新。
    // 结果自持，下一手可复用同一输出。效率模式使用网络后备时须传入已加载权重的模型。
    void analyze(Game &game, const thrp::Move &move, const ThrP::Config &config, EfficiencyResult &result);
    template <class KeepRunning>
    bool analyze(Game &game, const thrp::Move &move, const ThrP::Config &config, EfficiencyResult &result, KeepRunning &&keepRunning) {
        if (!keepRunning()) return false;
        Cancellation task(keepRunning);
        analyze(game, move, config, result);
        return !task.cancelled();
    }
    void analyze(Game &game, const thrp::Move &move, const ThrP::Config &config, const thrp::Network::Model &model,
                 EfficiencyResult &result);
    template <class KeepRunning>
    bool analyze(Game &game, const thrp::Move &move, const ThrP::Config &config, const thrp::Network::Model &model,
                 EfficiencyResult &result, KeepRunning &&keepRunning) {
        if (!keepRunning()) return false;
        Cancellation task(keepRunning);
        analyze(game, move, config, model, result);
        return !task.cancelled();
    }
    void analyze(Game &game, const thrp::Move &move, const WinRate::Config &config, WinRateResult &result);
    template <class KeepRunning>
    bool analyze(Game &game, const thrp::Move &move, const WinRate::Config &config, WinRateResult &result, KeepRunning &&keepRunning) {
        if (!keepRunning()) return false;
        Cancellation task(keepRunning);
        analyze(game, move, config, result);
        return !task.cancelled();
    }

  private:
    struct Workspace;
    Workspace &getWorkspace();
    bool opening(const Position::State &position);
    void efficiency(Game &game, const thrp::Move &move, const ThrP::Config &config, const thrp::Network::Model *model,
                    EfficiencyResult &result);
    template <class Board>
    void prepare(const Position::State &source, Position::State &position, Position::Pool &positions, Board &board);
    template <class Board>
    void islands(const Board &board, DynamicBitset &island);
    template <class Board>
    int cost(const Board &board, const Position::State &position, const DynamicBitset &island);
    template <class Board>
    bool local(const Board &board, const Position::State &position, const thrp::Move &move);
    struct Thresholds {
        long double great, inaccurate, mistake, blunder;
    };
    template <class Result>
    void grade(const thrp::Move &move, Result &result, double tolerance, const Thresholds &thresholds);
    Grade classify(long double loss, long double lead, double tolerance, const Thresholds &thresholds);
};

} // 命名空间 mss
