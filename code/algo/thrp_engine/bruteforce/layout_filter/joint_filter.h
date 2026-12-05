#pragma once

#include "algo/thrp_engine/bruteforce/layout_filter/layout_filter.h"

namespace mss::thrp {

// 共享活跃区扫描，在同一决策图上筛选雷图和可达到目标的点击方案。
struct LayoutFilter::JointFilter {
    struct Result {
        bool completed; // 超出内存或状态表示容量时为假，调用方改用逐盘筛选。
        unsigned long long legal; // 仅筛完时有效，为筛选前的合法摆法总数。
        unsigned long long visited; // 本次联合筛选处理的中间状态数，中途回退时保留。
    };

    // geometry、boardState、constraints 来自同一有解的盘面。spent 是已付点击，门槛为正整数百分数。
    // config.jointMemoryBytes 为状态表与求解缓冲的分配上限，须为正。扩容时同时计入新旧缓冲。
    // matches 由调用方清空，完成时写入达标雷图，允许零张。中途停止时不写雷图。
    // progress 收到截至该时刻的 visited；输入借用至返回。回调不得在同一线程开始任何位宽的筛选。
    template <int Words>
    Result select(const Board::Geometry<Words> &geometry, const BoardState<Words> &boardState, int spent,
                  const Constraints<Words> &constraints, const Config &config,
                  vector<LayoutFilter::Layout<Words>> &matches, const std::function<void(const unsigned long long &)> &progress);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    struct SearchBudget;
    struct MineGraph;
    struct FrontierStep;
    struct DecisionDiagram;
    struct Clicks;
};

} // 命名空间 mss::thrp
