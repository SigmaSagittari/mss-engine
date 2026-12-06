#pragma once

#include <cstdint>

#include "algo/probability_engine/logic_component/logic_component.h"
#include "algo/probability_engine/probability/observe.h"
#include "algo/probability_engine/probability/probability.h"
#include "core/datastructure/vector.h"

namespace mss {

struct Position {
    struct Config {
        probability::ShapeSolver::Config shapeSolver;

        void hash(U128Hasher &hasher) const;
    };

    struct LogicComponentResult {
        probability::LogicComponent::Result result;
        probability::LogicComponent::Pool pool;

        LogicComponentResult() : version(0), valid(false) {}

      private:
        friend struct Position;
        std::uint64_t version;
        bool valid;
    };

    struct State {
        probability::ObservedBoard::Result board;
        probability::Basic::Result basic;
        probability::Structure::Result structure; // 实例 ID 来自 Pool::structure。update 后在查询同步前仍是旧划分。

        State(const probability::ObservedBoard::Result &board, const Config &config);
        const Config &config() const { return config_; }
        int remainingSafe() const { return remainingSafe_; }
        // 更新后续计算的求解参数；同盘已完成的分布和概率可继续使用。
        void setShapeSolverConfig(const probability::ShapeSolver::Config &config) { config_.shapeSolver = config; }

      private:
        friend struct Position;
        void recountSafe();
        Config config_; // 该盘面及其所有假设局面共用的概率求解配置。
        int remainingSafe_; // 尚未揭开的安全格数，含已知安全格。
        LogicComponentResult logicComponents;
        probability::ObservedBoard::Delta pendingBoard;
        probability::Basic::Delta pendingBasic;
        std::uint64_t probabilityVersion;
    };

    enum class CheckError { None, BasicConflict, MineCountConflict, ComponentConflict };

    struct CheckedResult {
        State state; // error 为 None 时有效。
        CheckError error;
        long double totalWays; // 符合各数字和总雷数的摆法数，无解时为 0。
    };

    struct ProbabilityResult {
        probability::Probability::BoxResult boxes; // 外层切片来自 Probability::Pool::instanceBoxes，内层来自 boxProbabilities。
        long double totalWays; // 满足全盘约束的布局数；为零时 boxes 为空。
    };

    // 各层增量的切片来自 Pool 中的同名字段，退池或清空后失效。
    struct Delta {
        probability::ObservedBoard::Delta board;
        probability::Basic::Delta basic;
        probability::Structure::Delta structure;

        Delta(const probability::ObservedBoard::Delta &board, const probability::Basic::Delta &basic, const probability::Structure::Delta &structure)
            : board(board), basic(basic), structure(structure), safeChange(0), logicComponentVersion(0), probabilityVersion(0) {}

      private:
        friend struct Position;
        int safeChange; // 正向应用时未揭安全格数的变化。
        std::uint64_t logicComponentVersion; // 变更前的分块版本，0 表示当时没有可用结果。
        std::uint64_t probabilityVersion; // 变更前的概率版本。撤回时只有池仍保留同一版本才复用。
    };

    struct Pool {
        probability::ObservedBoard::Pool board;
        probability::Basic::Pool basic;
        probability::Structure::Pool structure;
        probability::ShapeSolver::DistributionPool distributions;
        probability::Probability::Pool probabilities;

        Pool()
            : basic(board), distributions(structure), probabilities(distributions),
              logicComponentVersion(0), probabilityVersion(0), cachedProbability{} {}
        Pool(const Pool &) = delete;
        Pool &operator=(const Pool &) = delete;

        void clear();
        // 从 delta 的四个起点截断池尾。截掉的增量记录须已用完。
        void popDelta(const Delta &delta);

      private:
        friend struct Position;
        std::uint64_t logicComponentVersion; // 同一个池里的分块分析使用不同版本号。
        std::uint64_t probabilityVersion; // 对应 cachedProbability 的版本，State 用零表示待重算。
        ProbabilityResult cachedProbability;
    };

    // 从可信盘面构建 Basic 和 Structure。
    State analyze(const probability::ObservedBoard::Result &board, Pool &pool, const Config &config);
    // 用 result.board 重建可信局面，沿用本局配置与容器容量。原局面的池切片与缓存全部失效。
    void rebuild(State &result, Pool &pool);
    // 从人工盘面构建局面并返回合法摆法数。分布存入 probabilityPool.distributions，它须绑定 pool.structure。
    CheckedResult analyzeChecked(const probability::ObservedBoard::Result &board, Pool &pool, const Config &config, probability::Probability::Pool &probabilityPool);

    // 更新盘面和 Basic，保留池尾增量供下次查询时合并更新 Structure。
    // 同一局面的待处理增量须连续追加到同一个池。
    // 同批格号互异，previous 是当前观测值。支持 Hidden 变为数字、ForcedMine 或 ForcedSafe，以及 ForcedSafe 揭成数字。
    void update(State &result, const vector<probability::ObservedBoard::Delta::Change> &changes, Pool &pool);
    // 合并应用待处理的变更，供直接读取 Structure 的调用者使用。
    void updateStructure(State &result, Pool &pool);
    // 用于搜索：先同步根局面，再应用本批变更并记录可重放、可撤回的三层增量。
    Delta updateWithDelta(State &result, const vector<probability::ObservedBoard::Delta::Change> &changes, Pool &pool);
    // 正向要求 result 对应变更前的局面，逆向要求 result 对应变更后的局面；两者均保留增量记录。
    void applyDelta(State &result, const Delta &delta, const Pool &pool, bool reverse = false);

    // 同一盘面复用概率。局面改动后下次调用重算，返回的切片借用 pool.probabilities。
    ProbabilityResult analyzeProbability(State &result, Pool &pool);
    // 先同步 Structure，再向指定的概率池追加本次结果。probabilities.distributions 绑定 pool.structure。
    ProbabilityResult analyzeProbability(State &result, Pool &pool, probability::Probability::Pool &probabilities);
    // 先同步 Structure，再返回满足当前盘面和总雷数的摆法数。
    long double countWays(State &result, Pool &pool);
    // 变更契约同 update。临时应用变更，校验受影响的数字约束后计数，并立即撤回。
    // 原盘面的概率缓存与 LogicComponent 结果均保持有效。
    long double countWays(State &result, const vector<probability::ObservedBoard::Delta::Change> &changes, Pool &pool);

    // 计算点开 cell 后出现 0～8 或踩雷的概率。cell 是隐藏格或未揭必安格。
    // position 的 Structure 已同步。probability 对应当前盘面，切片来自 probabilities。
    void observe(const State &position, const ProbabilityResult &probability, const probability::Probability::Pool &probabilities,
                 probability::ObservedBoard::CellId cell, probability::Observe::Result &result);

    // 按需分析当前盘面。返回结果和切片借用 result，重新分析后失效，实例 ID 来自 pool.structure。
    const LogicComponentResult &analyzeLogicComponents(State &result, Pool &pool);

    enum class Group { StructureInstance, LogicComponent };
    struct MineCount {
        int mines;
        long double ways;
        long double probability;
    };

    // 覆写 cell 所在组的可行雷数档。ways 只数本组的摆法，probability 计入整盘剩余雷数。格子不属于所选类型的组时，输出为空。
    void groupMineCounts(State &result, Pool &pool, probability::ObservedBoard::CellId cell, Group group, vector<MineCount> &counts);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    probability::ObservedBoard::Delta updateBoard(State &state, const vector<probability::ObservedBoard::Delta::Change> &changes, probability::ObservedBoard::Pool &pool);
    void analyzeDistributions(const State &result, probability::ShapeSolver::DistributionPool &pool, vector<probability::ShapeSolver::DistributionId> &distributionIds);
    long double countWaysUncached(const State &result, Pool &pool);
    bool validBasicDelta(const probability::ObservedBoard::Result &board, const probability::Basic::Result &basic, const probability::Basic::Delta &delta, const probability::Basic::Pool &pool);
};

} // 命名空间 mss
