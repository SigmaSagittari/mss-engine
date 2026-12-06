#pragma once

#include <deque>

#include "algo/winrate_engine/selection/selection.h"
#include "algo/winrate_engine/winrate_result.h"
#include "core/datastructure/optional.h"

namespace mss::winrate {

// 建立和推进猜测搜索树。根招的发布序号与树中首招下标一致。
struct AnytimeSearch {
    struct Config {
        struct Risk {
            int coarsePrefix; // 自动根筛使用的前缀，每格只取一个方向事件。
            int eventLimit; // 正式评分最多采用的方向事件数。
        };

        int rootWidth, secondWidth, deeperWidth; // 自动首招、第二步及更深层的宽度，均为正。
        int templatePrefix; // Forced/Semi 及正式长期风险共用此前缀。
        optional<Risk> risk; // 为空时只做 Forced/Semi 检测。
        // 续搜由 advance() 按批接收节点预算，此处留空。recommend() 和 recommendCached()
        // 在一次调用内完成，必须提供预算。0 表示只评根层，留空触发断言。
        optional<long long> recommendationBudget;
    };

    struct Pool {
        struct Move;
        struct Branch {
            Position::Delta delta; // 属于 start 使用的 positions。清池后失效。
            long double probability, value;
            int parent, digit, knownSafe, expandedDepth;
            int probabilityIndex; // 父招深度对应层内的概率下标。展开或终止后为 -1。
            vectorPool<Move>::vector children;
            bool finished;
        };

        struct Move {
            long double value, progressMultiplier;
            probability::ObservedBoard::CellId cell;
            int depth, parent, expandedDepth; // 根招的 parent 为 -1。
            vectorPool<Branch>::vector children;
            bool finished;
        };

        struct ProbabilityLayer {
            probability::Probability::Pool probabilities;
            vector<Position::ProbabilityResult> results; // 切片在本层 probabilities 中。
            int pending; // 本层尚需概率来展开的分支数。

            ProbabilityLayer(probability::ShapeSolver::DistributionPool &distributions) : probabilities(distributions), pending(0) {}
        };

        vectorPool<Move> moves;
        vectorPool<Branch> branches;
        std::deque<ProbabilityLayer> layers; // 从 firstLayerDepth 起连续存放，借用本次开始用的 positions.distributions。
        vector<long double> rootRisk; // 只对应 moves 的前 rootCount 项。
        Position::Delta deltaStart; // 记录确认根必雷之后的增量起点。
        int firstLayerDepth; // 更浅的概率层已无后续分支，整层释放。
        int rootCount;
        int resumeBranch; // 待续搜的分支下标，-1 表示没有断点。
        int secondWidth, deeperWidth;
        bool active; // positions 中留有本搜索的增量尾段时，deltaStart 才有效。

        Pool();
        Pool(const Pool &) = delete;
        Pool &operator=(const Pool &) = delete;
        // 回收各层概率和原 positions 的增量尾段。析构只释放自持容器。
        void clear(Position::Pool &positions);
    };

    // 将根层结果直接写入已清空的 pool 和 result。空 requested 为自动选招，非空保留全部指定招。
    // 必雷写回后开始记录增量尾段。活动期间不得向 positions 追加外部增量或清空该池。
    void start(Position::State &position, Position::Pool &positions, const Config &config,
               const vector<probability::ObservedBoard::CellId> &requested, Pool &pool, WinRateResult &result);
    // 只从当前根盘面推进。返回前恢复带确认必雷的根盘面。
    void advance(Position::State &position, Position::Pool &positions, long long nodeBudget, Pool &pool, WinRateResult &result);
    // 用 recommendationBudget 自动推荐一格。调用结束时回收本次搜索尾段。
    void recommend(Position::State &position, Position::Pool &positions, const Config &config,
                   vector<probability::ObservedBoard::CellId> &recommendations);

  private:
    struct Workspace;
    Workspace &getWorkspace();

    template <bool Publish>
    void buildRoot(Position::State &position, Position::Pool &positions, const Config &config,
                   const vector<probability::ObservedBoard::CellId> &requested, Pool &pool, WinRateResult &result);
    template <bool Publish>
    void expand(Position::State &position, Position::Pool &positions, long long nodeBudget, Pool &pool, WinRateResult &result);
    vectorPool<Pool::Move>::vector append(const vector<Selection::Evaluation::Move> &selected,
                                         const vectorPool<Selection::Evaluation::Outcome> &outcomes,
                                         int parent, int depth, Pool &pool, Pool::ProbabilityLayer &layer);
    // resume 是续搜的招法下标，-1 表示从本层开头处理。
    vectorPool<int>::vector orderMoves(vectorPool<Pool::Move>::vector children, int depth, int resume,
                                      const Pool &pool, vectorPool<int> &order);
    void preparePosition(Position::State &position, Position::Pool &positions, int index, Pool &pool,
                         Selection::Evaluation &evaluation, long long &budget);
    void record(const Pool &pool, int root, WinRateResult &result);
    // 无根招时返回 -1。
    int bestRoot(const Pool &pool);
};

} // 命名空间 mss::winrate
