#pragma once

#include "core/cancellation.h"

#include "algo/winrate_engine/strategy/anytime_search/selection/selection.h"
#include "core/datastructure/vector_pool.h"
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

        void hash(U128Hasher &hasher) const;
    };

    // 独立保存已发布的招法、数字结局和逐层评分。复制、清池或开始新搜索不影响已有快照。
    struct Result {
        enum class Completion { Searching, Finished };
        enum class Reason { None, Forced, Semi, ScoreWins }; // Forced 为封闭等概率盲猜，Semi 为假设该格为雷时形成盲猜。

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
            long double value; // 当前已发布的搜索估值，含适用的长期风险补偿。
            probability::ObservedBoard::CellId cell;
            int depth; // Anytime 已发布的深度，刚评出首招时为 0。
            vectorPool<Outcome>::vector outcomes; // 属于 Result::outcomes，按原有数字结局顺序。
            int firstLayer, lastLayer; // 下标相对本结果的 history，无记录时均为 -1。

            Move(probability::ObservedBoard::CellId cell, long double value, int depth)
                : value(value), cell(cell), depth(depth), outcomes{0, 0}, firstLayer(-1), lastLayer(-1) {}
        };

        Completion completion;
        Reason reason;
        long long nodes; // Observe 及概率分析次数。
        int completedDepth; // 所有根招均已完成的搜索深度。暂停时个别招法的 depth 可以更深。
        vector<Move> moves;
        vectorPool<Outcome> outcomes;
        vector<Layer> history;
        int recommended; // moves 中的下标，无可推荐格时为 -1。

        Result()
            : completion(Completion::Finished), reason(Reason::None),
              nodes(0), completedDepth(0), recommended(-1) {}
    };

    struct Pool {
        Pool() = default;
        Pool(const Pool &) = delete;
        Pool &operator=(const Pool &) = delete;
        void clear();
        bool searching() const { return targetDepth != 0; }

      private:
        friend struct AnytimeSearch;
        struct Step { int move, outcome; };
        AnytimeTree tree;
        vectorPool<AnytimeTree::Move>::vector roots{};
        vector<Step> resume; // 暂停路径，按根到叶的次序存储。
        vector<long double> rootRisk;
        int secondWidth = 0, deeperWidth = 0;
        int completedDepth = 0, targetDepth = 0, nextDepth = 0;
        long long nodes = 0;
    };

    // 结束旧搜索并覆写 result。
    // 空 requested 为自动选招，非空保留全部指定招。
    // 由 WinRate 先写回概率必雷。续搜使用同一根局面及其结构池，期间不得清空结构池。
    void start(Position::State &position, Position::Pool &positions, const Config &config,
               const vector<probability::ObservedBoard::CellId> &requested, Pool &pool, Result &result);
    template <class KeepRunning>
    bool start(Position::State &position, Position::Pool &positions, const Config &config,
               const vector<probability::ObservedBoard::CellId> &requested, Pool &pool, Result &result, KeepRunning &&keepRunning) {
        if (!keepRunning()) return false;
        Cancellation task(keepRunning);
        start(position, positions, config, requested, pool, result);
        return !task.cancelled();
    }
    // 只从当前根盘面推进。返回前恢复带确认必雷的根盘面。
    void advance(Position::State &position, Position::Pool &positions, long long nodeBudget, Pool &pool, Result &result);
    template <class KeepRunning>
    bool advance(Position::State &position, Position::Pool &positions, long long nodeBudget, Pool &pool, Result &result, KeepRunning &&keepRunning) {
        if (!keepRunning()) return false;
        Cancellation task(keepRunning);
        advance(position, positions, nodeBudget, pool, result);
        return !task.cancelled();
    }
    // 用 recommendationBudget 自动推荐一格。调用结束时回收本次搜索尾段。
    void recommend(Position::State &position, Position::Pool &positions, const Config &config,
                   vector<probability::ObservedBoard::CellId> &recommendations);

  private:
    struct Workspace;
    Workspace &getWorkspace();

    // 只评根层时直接返回格号，否则保留可推进的树。
    int buildRoot(Position::State &position, Position::Pool &positions, const Config &config,
                  const vector<probability::ObservedBoard::CellId> &requested, Pool &pool, Result *result, bool keep);
    void expand(Position::State &position, Position::Pool &positions, long long nodeBudget, Pool &pool, Result *result);
    vectorPool<int>::vector orderMoves(vectorPool<AnytimeTree::Move>::vector children, int level, const Pool &pool, vectorPool<int> &order);
    void preparePosition(Position::State &position, Position::Pool &positions, int move, int outcome, int level,
                         Pool &pool, LiteEval::Result &evaluation, long long &budget);
    void record(const Pool &pool, int root, Result &result);
    int bestRoot(const vector<AnytimeTree::Move> &moves, int count, const vector<long double> &risk);
};

} // 命名空间 mss::winrate
