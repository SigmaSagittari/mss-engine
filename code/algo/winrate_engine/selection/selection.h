#pragma once

#include "algo/probability_engine/probability/observe.h"
#include "core/datastructure/grid.h"
#include "core/datastructure/span.h"
#include "game/position.h"

namespace mss {

struct Selection {
  private:
    // 用 LogicComponent 分块。如果有候选来自至少有 spaceThreshold 个可点格的块，
    // 就跳过较小块里的猜测格。候选都来自较小块时照常选。
    static constexpr int spaceThreshold = 8;
    static constexpr long double selectionThreshold = 0.10L; // 与最低雷率的允许差值。
    static constexpr long double selectionThreshold2 = 0.20L; // 第二档允许比全盘最低雷率高多少。

    friend struct AnytimeSearch;
    enum class Range : unsigned char { First, Second, Fallback };

    struct Cell {
        ObservedBoard::CellId cell;
        long double mine;
        bool preferred;
        Range range;
        bool removed;
    };

    struct Frontier {
        struct Cell {
            ObservedBoard::CellId id;
            long double mine;
        };
        vector<Cell> cells;
        int knownSafe;

        Frontier() : knownSafe(-1) {}
    };

  public:
    struct Candidate {
      private:
        friend struct Selection;
        friend struct AnytimeSearch;
        int linkedClears; // 已知本格安全时确定的格数，-1 表示剪枝未计算。

      public:
        ObservedBoard::CellId cell;
        Observe::Result observation;

        Candidate(ObservedBoard::CellId cell, const Observe::Result &observation)
            : linkedClears(-1), cell(cell), observation(observation) {}
    };

    struct Result {
        vector<Candidate> candidates;
        int nodes; // 本次实际执行的 Observe 和条件概率分析次数。

        Result() : nodes(0) {}
    };

    // 写出筛完的候选及每格点开后出现各个数字或踩雷的概率。
    // probability 对应当前盘面，切片来自 probabilities。positions 用于临时改盘，返回时盘面已恢复。
    // detected 为 nullptr 时从全盘筛常规候选，不足两格才筛第二档。
    // 第二档筛完仍不足两格时，再从更外面按雷率补到两格，或扫完剩余候选。
    // 最低雷率的格子全是死格时，用全盘最低非死格重算两档阈值和 T 格准入门槛。
    // T 格安全率须高于基准安全率的 95%，有必安时跳过这批 T 格。
    // influences 可借用与盘面同尺寸的粗 LTR。网格保存每格的补偿概率。
    // detected 指向自动检出的 50-50 候选时，只在组内按雷率排序并筛选。
    // 两条路径都启用互换、等价和支配剪枝。
    // result.nodes 记录计算数字概率和重算条件概率的次数。
    void select(Result &result, Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                Probability::Pool &probabilities, const vector<ObservedBoard::CellId> *detected, const Grid<long double> *influences);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    // 用当前盘面的雷率筛选并排序，覆盖 cells。每格保留常规范围、第二范围或兜底的归属，供调用方逐格筛选。
    void collect(vector<Cell> &cells, Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                 const Probability::Pool &probabilities, const vector<ObservedBoard::CellId> *detected,
                 const Grid<long double> *influences, int *rootNodes = nullptr);
    bool offEdgeCandidate(const ObservedBoard::Result &board, ObservedBoard::CellId cell);
    bool isDead(const Observe::Result &observation);
    // 相邻候选各自独有的邻格全为必雷时，两格可互换。
    bool interchangeable(const Position::State &position, const Position::ProbabilityResult &probability,
                         const Probability::Pool &probabilities, ObservedBoard::CellId lhs, ObservedBoard::CellId rhs);
    // 假设 candidate 是雷，按等价和支配规则标记 following 中要删的格。只检查 lastRange 及之前的范围。
    // 返回重算概率的次数，并保存 candidate 为安时带出的必安格数。调用结束时恢复盘面。
    int removeExchange(Candidate &candidate, span<Cell> following, Range lastRange, Frontier &frontier,
                       Position::State &position, Position::Pool &positions, const Position::ProbabilityResult &probability,
                       Probability::Pool &probabilities);
};

} // 命名空间 mss
