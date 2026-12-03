#pragma once

#include "algo/probability_engine/observed_board/observed_board.h"
#include "core/datastructure/vector_pool.h"

namespace mss::winrate {

// 已发布的招法、结局评分和历史。结果自持全部数据，可独立拷贝。
struct WinRateResult {
    enum class Engine { None = 0, Safe = 1, LowRisk = 2, Anytime = 3, BruteForce = 4 };
    enum class Completion { Searching, Finished, TargetMine }; // TargetMine 表示没有必安且指定格中有确定雷。
    enum class Reason { None, Safe, Forced, Semi, ScoreWins }; // Forced 为封闭等概率盲猜，Semi 为假设该格为雷时形成盲猜。

    struct Outcome {
        long double value; // 揭出该数字后所得评分，未乘该结局的概率。
        int digit;
    };

    struct Layer {
        long double value;
        int depth;
        int next; // 同一招的下一条记录，链尾为 -1。
    };

    struct Move {
        long double value; // 必安或 LowRisk 为安全率，精确解为胜率，Anytime 为当前已发布分数。
        probability::ObservedBoard::CellId cell;
        int depth; // Anytime 已发布的深度，刚评出首招或非 Anytime 时为 0。
        vectorPool<Outcome>::vector outcomes; // 属于本结果的 outcomes，按原有数字结局顺序。
        int firstLayer, lastLayer; // 下标属于 history，无记录时均为 -1。

        Move(probability::ObservedBoard::CellId cell, long double value, int depth)
            : value(value), cell(cell), depth(depth), outcomes{0, 0}, firstLayer(-1), lastLayer(-1) {}
    };

    Engine engine;
    Completion completion;
    Reason reason;
    long long nodes; // Anytime 计 Observe 及概率分析次数，精确解计递归节点。
    int completedDepth; // 所有根招均已完成的搜索深度。暂停时个别招法的 depth 可以更深。
    vector<Move> moves;
    vectorPool<Outcome> outcomes;
    vector<Layer> history;
    int recommendedFirst, recommendedCount; // moves 里的连续区间，无推荐时 count 为 0。

    WinRateResult()
        : engine(Engine::None), completion(Completion::Finished), reason(Reason::None),
          nodes(0), completedDepth(0), recommendedFirst(0), recommendedCount(0) {}
};

} // 命名空间 mss::winrate
