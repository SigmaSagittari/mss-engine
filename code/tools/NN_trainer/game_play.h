#pragma once

#include "infer_reservoir.h"
#include "core/datastructure/bit_mask.h"
#include "game/game.h"

#include <functional>

namespace mss::nn_trainer {

// 完整对局、采样主盘和 CRN 续打共用的单盘推进。调用者拥有并调度 Match。
struct GamePlay {
    // 采样主盘还会直接走完已有确切解的残局。
    enum class OpeningMode { Match, Sample };
    enum class AutomaticSource { ProvedOptimal, Endgame };

    struct Opening {
        U128 gameSeed;
        int bv;
    };

    // 拥有一盘的引擎状态与计击。开局或续打时可反复复用同一对象。
    struct Match {
        Match();
        Match(const Match &) = delete;
        Match &operator=(const Match &) = delete;
        ~Match();

        Game::State state() const;
        // 只读借用当前公开盘面和实旗。推进或重开本盘前完成读取。
        const probability::ObservedBoard::Result &board() const;
        const DynamicBitset &flags() const;
        // 含续打起点之前已经付出的点击。
        int paid() const;

      private:
        friend struct GamePlay;
        struct State;
        State *state_;
    };

    // 只持有回包后选招所需的数据，可在工作线程之间独占交接。
    // 从提交到收取对应 tag 期间，保持 logits 的位置稳定并交由推理底座写入。
    struct Turn {
        vector<thrp::Move> candidates;
        vector<float> logits;

        Turn();
        Turn(const Turn &) = delete;
        Turn &operator=(const Turn &) = delete;
        ~Turn();

      private:
        friend struct GamePlay;
        struct State;
        State *state;
    };

    // 以系统真随机种子开 16×16、40 雷的高潜新盘（3BV/DOM > 160%），首击 (0,0) 必安全。
    // 回放使用已保存的真实种子，也只开首格。两种开局的主盘均继续到胜负确定。
    Opening open(Match &match, OpeningMode mode);
    Opening open(Match &match, U128 gameSeed);
    // 指定完整的 16×16、40 雷雷图，首格安全。返回 3BV，只打开首格。
    int open(Match &match, const Grid<char> &layout);

    // 按相容雷图重建根局面，继承根盘的累计击数，在预算允许时执行本次续打的首招。
    // rollout 与 root 为不同对象。mines 按盘面行优先的格号置位，worldBv 为该雷图的累计击数上限。
    // 根盘冻结期间可并发开始多条续打。已付点击等于 worldBv 时仍可执行下一击。
    void startRollout(Match &rollout, const Match &root, const bitMask<4> &mines, int worldBv, const thrp::Move &first);

    // 直接执行可确定的招法，直到需要策略评分、对局结束或续打严格超过其累计击数上限。
    // 返回 true 时覆写同序的候选和特征，主盘含完整存活标记。返回 false 时没有新决策。
    // 提交推理后可独立复用 input。
    bool nextDecision(Match &match, Turn &turn, InferReservoir::Input &input);
    // 每执行一手自动招后同步调用 observe，此时可读取新的公开盘面、旗和点击数。
    bool nextDecision(Match &match, Turn &turn, InferReservoir::Input &input,
                      const std::function<void(const thrp::Move &, AutomaticSource)> &observe);

    // 执行本局当前的已评分决策并返回所选的原候选下标，或执行当前局面的给定招法。
    // 评分须已收取对应 tag。续打与主盘各自沿用开始该局时确定的计击规则。
    int play(Match &match, Turn &scored);
    void play(Match &match, const thrp::Move &move);

  private:
    template <bool Observe>
    bool advance(Match &match, Turn &turn, InferReservoir::Input &input,
                 const std::function<void(const thrp::Move &, AutomaticSource)> *observe);
    struct Workspace;
    Workspace &getWorkspace();
};

} // 命名空间 mss::nn_trainer
