#pragma once

#include <cstdint>

#include "core/datastructure/span.h"
#include "core/datastructure/vector.h"

namespace mss::thrp {

struct NetworkType {
    // cell 为行优先格号。三个掩码按 forEachAdjacent 实际访问的邻格编号，边界外不占位。
    // 单开三个掩码全为零。双击先增减实旗，再直接揭开 opened 中的邻格。
    struct Candidate {
        int cell;
        std::uint8_t addFlags, removeFlags, opened;
        bool safe; // 直接揭开的格子均为必安格，不计零区展开。
    };

    // 自持一次推理所需的数据。盘面按通道、行、列排列，每招一行特征，与 moves 同序。
    struct Input {
        int rows, cols, mines;
        vector<Candidate> moves;
        vector<float> boardFeatures;        // 20 × rows × cols
        vector<float[9]> candidateFeatures;

        Input() : rows(0), cols(0), mines(0) {}
        Input(const Input &) = delete;
        Input &operator=(const Input &) = delete;
    };

    struct Prediction {
        vector<float> scores; // 与输入候选同序。取消时不发布分数。
        float lambda;         // 实际使用的斜率，外部只提供分数时为 0。
        bool cancelled;

        Prediction() : lambda(0), cancelled(false) {}
    };

    // 加载成功后可供多个线程同时只读。行列指模型训练规格，不限制推理盘面大小。
    struct Model {
        struct Weights {
            int width, blocks, policySize, knots;
            bool expSlope;
            float boost;
            vector<float> tables, weights;

            float scoreScale(float lambda) const;
        };

        Model();
        bool loadBundle(span<const unsigned char> bytes); // 校验失败保留原模型。
        bool hasWeights() const { return data.weights.size != 0; }
        bool conditional() const;
        int rows() const;
        int cols() const;

        const Weights &parameters() const { return data; }

      private:
        Weights data;
    };
};

} // 命名空间 mss::thrp
