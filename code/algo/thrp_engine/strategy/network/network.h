#pragma once

#include "algo/thrp_engine/base/move.h"
#include "core/datastructure/grid.h"
#include "core/datastructure/span.h"
#include "core/datastructure/vector.h"
#include "game/position.h"

namespace mss::thrp {

struct Network {
    struct Config {
        int rows, cols;
    };

    // 仅指定尺寸即可交给外部推理。同步推理前由调用方加载权重。
    struct Model {
        Model(int rows, int cols);
        // 校验并自持权重。与规格不匹配时返回 false，保留原模型。
        bool loadWeights(span<const float> weights);
        int rows() const;
        int cols() const;
        // 16×16 权重也用于 16×30，实际推理尺寸由 Decision 提供。
        bool supports(int rows, int cols) const;
        bool hasWeights() const;

      private:
        friend struct Network;
        int rows_, cols_;
        vector<float> weights_;
    };

    // 一次推理的完整输入。可独占移交给其他线程，不借用模型、局面或临时存储。
    struct Decision {
        struct Candidate {
            Move move;
            bool safe; // 该招直接揭开的格子全部概率必安，不计零区展开。
            std::uint8_t opened; // 双击直接揭开的邻格，单开为 0。
        };

        int rows, cols;
        vector<Candidate> moves;       // 只保留已通过精确校验的候选，顺序与推理输出一致。
        vector<float> boardFeatures;   // 全盘共享一行，size 为特征维度及步长，单位为 float。
        Grid<float> candidateFeatures; // 每招一行，rows() == moves.size，cols() 为特征维度及行步长，单位为 float。

        Decision() : rows(0), cols(0) {}
        Decision(const Decision &) = delete;
        Decision &operator=(const Decision &) = delete;
        void swap(Decision &other);
    };

    struct Result {
        struct Score {
            Move move;
            float score;
            bool safe; // 沿用对应候选的单招安全性。
        };

        vector<Score> moves; // 全部存活候选，顺序与 Decision 相同。
        int recommended;     // moves 中的下标，空结果为 -1。

        Result() : recommended(-1) {}
    };

    // 局面尺寸须满足 配置的行列数，不匹配视为配置错误，触发 assert_。
    // 按当前概率枚举候选，严格保优剪枝后精确校验存活性。返回风险筛选前的存活数，先清空 decision。
    // 原本唯一时只写 unique，清空 decision.moves。16×30 有安全招时限风险 10%，否则只留最低风险招。
    // 至少两招时按 decision.moves.size 推理。复盘传入的实招只豁免风险筛选，不跳过存活校验。
    int prepare(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                const Config &config, Move &unique, Decision &decision, const Move *played = nullptr);
    // 同步推理要求 model.hasWeights()，否则触发 assert_。按候选顺序覆写 scores，每招一个分值。
    void infer(const Model &model, const Decision &decision, vector<float> &scores);
    // 同步与外部推理共用。按候选顺序传入分值，直接返回选中的招，仅在需要时覆写完整快照。
    Move finish(const Decision &decision, span<const float> scores);
    Move finish(const Decision &decision, span<const float> scores, Result &result);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    void features(const Position::State &position, Decision &decision);
    int best(const Decision &decision, span<const float> scores);
};

} // 命名空间 mss::thrp
