#pragma once

#include "algo/zini_engine/base/move.h"
#include "core/datastructure/grid.h"
#include "core/datastructure/span.h"
#include "core/datastructure/vector.h"
#include "game/position.h"

namespace mss::thrp {

struct Network {
    struct Config {
        int rows, cols;
        float manualLambda; // 0 由条件模型自动估计，手动范围 [0.15, 1.20]。

        Config(int rows, int cols, float manualLambda = 0) : rows(rows), cols(cols), manualLambda(manualLambda) {}
    };

    // 标准初级只走证优和暴力。
    bool supports(int rows, int cols, int mines) const;

    struct Model {
        Model(int rows, int cols);
        // 离线训练工具读取独立的 FP32 单网。
        bool loadWeights(span<const float> weights);
        // 版本 03 只包含中级条件策略和自动估分网。失败保留原模型。
        bool loadBundle(span<const unsigned char> bytes);
        bool conditional() const;
        int rows() const;
        int cols() const;
        bool hasWeights() const;

      private:
        friend struct Network;
        float scoreScale(float lambda) const;
        int rows_, cols_;
        int width_, blocks_, policySize_, knots_;
        bool expSlope_;
        float boost_;
        vector<float> tables_, weights_;
    };

    // 一次推理的完整输入。可独占移交给其他线程，不借用模型、局面或临时存储。
    struct Decision {
        struct Candidate {
            zini::Move move;
            bool safe; // 该招直接揭开的格子全部概率必安，不计零区展开。
            std::uint8_t opened; // 双击直接揭开的邻格，单开为 0。
        };

        int rows, cols, mines;
        float manualLambda; // 含义与 Config 一致。
        vector<Candidate> moves;       // 只保留已通过精确校验的候选，顺序与推理输出一致。
        vector<float> boardFeatures;   // 全盘共享一行，size 为特征维度及步长，单位为 float。
        Grid<float> candidateFeatures; // 每招一行，rows() == moves.size，cols() 为特征维度及行步长，单位为 float。

        Decision() : rows(0), cols(0), mines(40), manualLambda(0) {}
        Decision(const Decision &) = delete;
        Decision &operator=(const Decision &) = delete;
        bool intermediate() const { return rows == 16 && cols == 16 && mines == 40; }
        bool expert() const { return rows == 16 && cols == 30 && mines == 99; }
        bool safeOnly() const { return !intermediate() && !expert(); }
        void swap(Decision &other);
    };

    struct Result {
        struct Score {
            zini::Move move;
            float score;
            bool safe; // 沿用对应候选的单招安全性。
        };

        vector<Score> moves; // 全部存活候选，顺序与 Decision 相同。
        int recommended;     // moves 中的下标，空结果为 -1。
        float lambda; // 本次条件推理实际使用的斜率，0 表示未使用条件网。

        Result() : recommended(-1), lambda(0) {}
    };

    // 自定义盘只保留必安招。先清空 decision，返回通过精确存活校验的招数。
    // 只有一招时只写 unique，至少两招时按 decision.moves.size 推理。
    int prepare(Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                const Config &config, zini::Move &unique, Decision &decision);
    // 同步推理要求 model.hasWeights()，否则触发 assert_。按候选顺序覆写 scores，条件网还原到 v5 分数尺度。
    // 返回本次使用的斜率，非条件网返回 0。取消时不发布分数。
    float infer(const Model &model, const Decision &decision, vector<float> &scores);
    // 同步与外部推理共用。按候选顺序传入分值，直接返回选中的招，仅在需要时覆写完整快照。
    zini::Move finish(const Decision &decision, span<const float> scores);
    zini::Move finish(const Decision &decision, span<const float> scores, Result &result);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    void features(const Position::State &position, Decision &decision);
    int best(const Decision &decision, span<const float> scores);
};

} // 命名空间 mss::thrp
