#pragma once

#include "algo/cancellation.h"

#include <cstdint>

#include "algo/probability_engine/probability/observe.h"
#include "algo/probability_engine/probability/probability.h"
#include "core/datastructure/dynamic_bitset.h"
#include "core/datastructure/vector.h"

namespace mss {

struct Position {
    struct Config {
        probability::ShapeSolver::Config shapeSolver;

        void hash(U128Hasher &hasher) const;
    };

    struct State {
        probability::ObservedBoard::Result board;
        // 玩家操作记录不参与概率推演与 Delta。
        DynamicBitset flags; // 当前实旗，可以放错。
        DynamicBitset usedFlags; // 已被双击使用过的旗位，拔旗后仍保留。
        int opens; // 单开和双击次数，不含插拔旗。
        int clicks() const { return opens + usedFlags.popcount(); }
        probability::Basic::Result basic;
        probability::Structure::Result structure; // 实例 ID 来自 Pool::structure。update 后在查询同步前仍是旧划分。

        State(const probability::ObservedBoard::Result &board, const Config &config);
        const Config &config() const { return config_; }
        int remainingSafe() const { return remainingSafe_; }
        // 更新后续计算的求解参数；同盘已完成的分布和概率可继续使用。
        void setShapeSolverConfig(const probability::ShapeSolver::Config &config) { config_.shapeSolver = config; }

      private:
        friend struct Position;
        friend struct Game;
        void recountSafe();
        // 仅记录概率确认写入的雷，外部盘面自带的 ForcedMine 不参与撤销。
        vector<probability::ObservedBoard::CellId> confirmedMines;
        // 实际揭格可以延迟同步。待合并变更随局面保存，与搜索增量互不截断。
        struct Pending {
            probability::ObservedBoard::Pool board;
            probability::Basic::Pool basic;

            Pending() : basic(board) {}
            Pending(const Pending &other) : board(other.board), basic(board) { basic.changes = other.basic.changes; }
            Pending &operator=(const Pending &other) {
                board = other.board;
                basic.changes = other.basic.changes;
                return *this;
            }
            void clear() {
                board.clear();
                basic.clear();
            }
        } pending;
        Config config_; // 该盘面及其所有假设局面共用的概率求解配置。
        int remainingSafe_; // 尚未揭开的安全格数，含已知安全格。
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

        // 仅用于向指定分支概率池追加的最新一次结果。退池后切片失效。
        void release(probability::Probability::Pool &pool) const;
    };

    // 各层增量的切片来自 DeltaPool 中的同名字段，退池或清空后失效。
    struct Delta {
        probability::ObservedBoard::Delta board;
        probability::Basic::Delta basic;
        probability::Structure::Delta structure;

        Delta(const probability::ObservedBoard::Delta &board, const probability::Basic::Delta &basic, const probability::Structure::Delta &structure)
            : board(board), basic(basic), structure(structure), safeChange(0), probabilityVersion(0) {}

      private:
        friend struct Position;
        int safeChange; // 正向应用时未揭安全格数的变化。
        std::uint64_t probabilityVersion; // 变更前的概率版本。撤回时只有池仍保留同一版本才复用。
    };

    // 可重放的增量独立于局面和推理缓存。跨调用保留时，由搜索树持有自己的增量池。
    struct DeltaPool {
        probability::ObservedBoard::Pool board;
        probability::Basic::Pool basic;
        probability::Structure::Pool::Deltas structure;

        DeltaPool() : basic(board) {}
        DeltaPool(const DeltaPool &) = delete;
        DeltaPool &operator=(const DeltaPool &) = delete;
        void clear();
        void pop(const Delta &delta);
    };

    struct Pool {
        DeltaPool deltas;
        probability::Structure::Pool structure;
        probability::ShapeSolver::DistributionPool distributions;
        probability::Probability::Pool probabilities;

        Pool()
            : distributions(structure), probabilities(distributions),
              probabilityVersion(0), cachedProbability{} {}
        Pool(const Pool &) = delete;
        Pool &operator=(const Pool &) = delete;

        void clear();
        // 从 delta 的四个起点截断池尾。截掉的增量记录须已用完。
        void popDelta(const Delta &delta) { deltas.pop(delta); }

      private:
        friend struct Position;
        std::uint64_t probabilityVersion; // 对应 cachedProbability 的版本，State 用零表示待重算。
        ProbabilityResult cachedProbability;
    };

    // 从可信盘面构建 Basic 和 Structure。
    State analyze(const probability::ObservedBoard::Result &board, Pool &pool, const Config &config);
    // 用 result.board 重建可信局面，沿用本局配置与容器容量。原局面的池切片与缓存全部失效。
    void rebuild(State &result, Pool &pool);
    // 从人工盘面构建局面并返回合法摆法数。分布存入 probabilityPool.distributions，它须绑定 pool.structure。
    CheckedResult analyzeChecked(const probability::ObservedBoard::Result &board, Pool &pool, const Config &config, probability::Probability::Pool &probabilityPool);

    // 更新盘面和 Basic，暂存变更供下次查询合并更新 Structure。
    // 同批格号互异，previous 是当前观测值。支持 Hidden 变为数字、ForcedMine 或 ForcedSafe，以及 ForcedSafe 揭成数字。
    void update(State &result, const vector<probability::ObservedBoard::Delta::Change> &changes);
    // 将概率推导出的必雷写回观测盘面，再返回同步后的概率。Game 撤销揭格时同时撤回后续推论。
    ProbabilityResult confirmMines(State &result, Pool &pool);
    // 合并应用待处理的变更，供直接读取 Structure 的调用者使用。
    void updateStructure(State &result, Pool &pool);
    // 用于搜索：先同步根局面，再应用本批变更并记录可重放、可撤回的三层增量。
    Delta updateWithDelta(State &result, const vector<probability::ObservedBoard::Delta::Change> &changes, Pool &pool);
    Delta updateWithDelta(State &result, probability::ObservedBoard::Delta::Change change, Pool &pool);
    // 将新分支直接记入搜索树持有的增量池。
    Delta updateWithDelta(State &result, probability::ObservedBoard::Delta::Change change, Pool &pool, DeltaPool &deltas);
    // 正向要求 result 对应变更前的局面，逆向要求 result 对应变更后的局面；两者均保留增量记录。
    void applyDelta(State &result, const Delta &delta, const Pool &pool, bool reverse = false);

    // 重放独立增量池中的分支。实例编号仍来自建立该分支的结构池。
    void applyDelta(State &result, const Delta &delta, const DeltaPool &deltas, const probability::Structure::Pool &structure, bool reverse = false);
    // 同一盘面复用概率。局面改动后下次调用重算，返回的切片借用 pool.probabilities。
    ProbabilityResult analyzeProbability(State &result, Pool &pool);
    // 先同步 Structure，再向指定的概率池追加本次结果。probabilities.distributions 绑定 pool.structure。
    ProbabilityResult analyzeProbability(State &result, Pool &pool, probability::Probability::Pool &probabilities);
    // 仅枚举概率推导出的额外必安格。调用者另取 basic.safeCells，并按需过滤玩家旗。
    // probability 与 probabilities 须来自当前局面的同一次分析。
    template <typename Callback>
    void safeCells(const State &state, const ProbabilityResult &probability, const probability::Probability::Pool &probabilities, Callback &&callback) const {
        probability.boxes.frontierCells(probabilities, state.structure, [&](probability::ObservedBoard::CellId cell, long double mine) {
            if (mine == 0.0L) callback(cell);
        });
        if (state.basic.unknownSum != 0 && probability.boxes.tCellProbability == 0.0L) state.basic.tCells(callback);
    }
    // 仅枚举概率推导出的额外必雷，不含 Basic 已标记的雷。
    template <typename Callback>
    void mineCells(const State &state, const ProbabilityResult &probability, const probability::Probability::Pool &probabilities, Callback &&callback) const {
        probability.boxes.frontierCells(probabilities, state.structure, [&](probability::ObservedBoard::CellId cell, long double mine) {
            if (mine == 1.0L) callback(cell);
        });
        if (state.basic.unknownSum != 0 && probability.boxes.tCellProbability == 1.0L) state.basic.tCells(callback);
    }
    // 先同步 Structure，再返回满足当前盘面和总雷数的摆法数。
    long double countWays(State &result, Pool &pool);
    // 变更契约同 update。临时应用变更，校验受影响的数字约束后计数，并立即撤回。
    // 原盘面的概率缓存保持有效。
    long double countWays(State &result, const vector<probability::ObservedBoard::Delta::Change> &changes, Pool &pool);

    // 计算点开 cell 后出现 0～8 或踩雷的概率。cell 是隐藏格或未揭必安格。
    // position 的 Structure 已同步。probability 对应当前盘面，切片来自 probabilities。
    void observe(const State &position, const ProbabilityResult &probability, const probability::Probability::Pool &probabilities,
                 probability::ObservedBoard::CellId cell, probability::Observe::Result &result);

    // 合法布局数超过 limit 时返回 false 且不回调。每次仅交付未确定的雷位，顺序不保证。
    // 回调期间不得修改局面或递归枚举。雷位数组仅在本次回调内有效。
    template <typename Callback> bool enumerate(State &state, Pool &pool, int limit, Callback &&callback);

  private:
    struct Enumeration {
        struct Component {
            mss::size_t offset, first, end; // 各 Box 赋值在 values 中的起点，及对应的 totals 区间。
            int minAfter, maxAfter; // 其余未枚举组件和 T 格合计可容纳的雷数范围。
        };
        vector<Component> components;
        vector<int> totals;
        vector<char> values;
        vector<probability::ObservedBoard::CellId> placed, freeCells;
        DynamicBitset fixed;
    };
    Enumeration &prepareEnumeration(const State &state, const Pool &pool, const ProbabilityResult &probability);
    struct Workspace;
    Workspace &getWorkspace();
    probability::ObservedBoard::Delta updateBoard(State &state, const probability::ObservedBoard::Delta::Change *changes, int count, probability::ObservedBoard::Pool &pool);
    Delta updateWithDelta(State &result, const probability::ObservedBoard::Delta::Change *changes, int count, Pool &pool, DeltaPool &deltas);
    void analyzeDistributions(const State &result, probability::ShapeSolver::DistributionPool &pool, vector<probability::ShapeSolver::DistributionId> &distributionIds);
    long double countWaysUncached(const State &result, Pool &pool);
    bool validBasicDelta(const probability::ObservedBoard::Result &board, const probability::Basic::Result &basic, const probability::Basic::Delta &delta, const probability::Basic::Pool &pool);
};

template <typename Callback>
bool Position::enumerate(State &state, Pool &pool, int limit, Callback &&callback) {
    const long double ways = countWays(state, pool);
    if (ways > limit) return false;
    if (ways == 0.0L) return true;
    const ProbabilityResult probability = analyzeProbability(state, pool);
    const Cancellation::Check check;
    Enumeration &data = prepareEnumeration(state, pool, probability);
    if (!check.running()) return false;
    const probability::Structure::Pool::Instances &instances = pool.structure.instances;
    const int mines = state.board.totalMines - state.basic.mineSum;
    vector<probability::ObservedBoard::CellId> &placed = data.placed;
    const vector<probability::ObservedBoard::CellId> &freeCells = data.freeCells;
    placed.clear();
    bool running = true;
    unsigned layouts = 0;
    auto placeFree = [&]<typename Place>(const Place &self, int start, int remaining) -> void {
        if (remaining == 0) {
            const vector<probability::ObservedBoard::CellId> &layout = placed;
            if ((layouts++ & 15) || check.running()) callback(layout);
            else running = false;
            return;
        }
        for (int i = start; running && i <= (int)freeCells.size - remaining; ++i) {
            placed.push_back(freeCells[i]);
            self(self, i + 1, remaining - 1);
            --placed.size;
        }
    };
    auto placeBox = [&]<typename Place, typename Visit>(const Place &self, const Visit &next, int index, mss::size_t start,
                                                       int box, int first, int remaining, int usedMines) -> void {
        const probability::Structure::Instance &instance = instances.list[state.structure.instanceIds[index]];
        if (remaining == 0) {
            if (box + 1 == (int)instance.boxes.count) next(next, index + 1, usedMines);
            else self(self, next, index, start, box + 1, 0, data.values[start + box + 1], usedMines);
            return;
        }
        const vectorPool<probability::Structure::CellId>::vector cells = instances.boxes.data[instance.boxes.offset + box];
        for (int i = first; running && i <= (int)cells.count - remaining; ++i) {
            const int cell = instances.cells.data[cells.offset + i];
            const bool fixed = data.fixed.test(cell);
            if (!fixed) placed.push_back(cell);
            self(self, next, index, start, box, i + 1, remaining - 1, usedMines);
            if (!fixed) --placed.size;
        }
    };
    auto visit = [&]<typename Visit>(const Visit &self, int index, int usedMines) -> void {
        if (index == (int)state.structure.instanceIds.size) {
            const int remaining = mines - usedMines;
            if (remaining >= 0 && remaining <= (int)freeCells.size)
                placeFree(placeFree, 0, probability.boxes.tCellProbability == 1.0L ? 0 : remaining);
            return;
        }
        const probability::Structure::Instance &instance = instances.list[state.structure.instanceIds[index]];
        const Enumeration::Component &component = data.components[index];
        mss::size_t start = component.offset;
        for (mss::size_t i = component.first; running && i < component.end; ++i, start += instance.boxes.count) {
            const int used = usedMines + data.totals[i];
            const int left = mines - used;
            if (left < component.minAfter || left > component.maxAfter) continue;
            placeBox(placeBox, self, index, start, 0, 0, data.values[start], used);
        }
    };
    visit(visit, 0, 0);
    return running;
}

} // 命名空间 mss
