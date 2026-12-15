#pragma once

#include "algo/winrate_engine/long_term_risk/fifty_fifty/template_data.h"
#include "core/datastructure/flat_hashtable.h"
#include "game/position.h"

namespace mss::winrate {

// 按 50-50 模板估算各格的长期风险补偿，单格诊断可查看本体和封口事件的概率。
struct LongTermRisk {
    struct Config {
        int prefix; // 取内置目录的前若干个模板，范围为 1 至目录总数。
        int eventLimit; // 每格最多计入的方向事件数，须为正数。
    };

    struct Result {
        long double compensation; // 以整盘合法布局总数为分母的长期风险概率补偿。
        long double body; // 假定该格为雷时，至少触发一个 50-50 棋形本体的条件概率。
        // 假定该格为雷时，第 k 项是无本体且恰好触发 k 个 50-50 封口限制事件的条件概率。
        vector<long double> restrictions;

        Result() : compensation(0.0L), body(0.0L) {}
    };

    struct Pool {
        struct Link { int match, slot; }; // matches 的下标和该棋形内的格位。
        struct Count {
            vectorPool<int>::vector key; // keys 中的条件签名。
            int next; // 哈希冲突链下一条，-1 为链尾。
            long double ways;
        };

        // 以下盘面数据在更换模板前缀时仍有效。
        vector<long double> mine; // 按行优先格号索引。
        vector<int> boxes; // 按原盘格号给出条件计数使用的等价组。
        vector<int> tGroup; // 首项为假定安全的 T 格，其余为同雷率的条件必安格。空表示尚未推导。
        bool allT; // tGroup 非空时，是否所有 T 格均在组内。
        vector<Count> counts;
        vectorPool<int> keys;
        FlatHashTable<unsigned long long, int> countIndex;

        // 以下索引和补偿仅对应当前前缀。
        vector<TemplateData::Match> matches;
        vector<vectorPool<Link>::vector> byCell; // 按格号索引 links 的切片。
        vectorPool<Link> links;
        vector<long double> linkedMines; // 有模板链接的格的雷率，升序。
        vector<long double> compensation; // 同一事件上限下各格已算出的补偿，负数表示未评。
        int eventLimit;
        int prefix; // 0 表示尚未匹配。

        Pool() : allT(false), eventLimit(0), prefix(0) {}
        // 开始评另一盘或概率改变后调用。保留容量供复用。
        void clear();
        // 与对半盲猜检测共享当前盘面的雷率。返回的引用在清池前有效。
        const vector<long double> &mineProbabilities(const Position::State &position, const Position::ProbabilityResult &probability,
                                                   const probability::Probability::Pool &probabilities);
    };

    // 返回内置 50-50 模板目录中的模板总数。
    int templateCount();
    // 按 config 评估 requested 中的格号，其余格的补偿为零。requested 为空时输出全零。
    // 非隐藏格及已确定安雷的格补偿为零。与 analyze 可共用同一盘面的池，返回前撤回临时假设。
    void score(Position::State &position, Position::Pool &positions, const Config &config,
               const vector<probability::ObservedBoard::CellId> &requested, Pool &pool, Grid<long double> &result);
    // cell 为盘面内的行优先格号。覆写单格结果，返回前撤回临时假设。
    // 非隐藏格、必安格和必雷格的 compensation 与 body 均为 0，restrictions 仅含 1。
    void analyze(Position::State &position, Position::Pool &positions, probability::ObservedBoard::CellId cell,
                 const Config &config, Pool &pool, Result &result);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    const TemplateData::Prefix &match(const Position::State &position, const Position::ProbabilityResult &probability,
                                      const probability::Probability::Pool &probabilities, int prefix, Pool &pool);
    template <bool Details, typename Events>
    long double influence(Position::State &position, Position::Pool &positions,
                          long double totalWays, probability::ObservedBoard::CellId cell, const TemplateData::Prefix &templates,
                          int eventLimit, Pool &pool, Events &events, Result *details = nullptr);
    template <typename Force>
    long double count(Position::State &position, Position::Pool &positions, Pool &pool, const vector<Force> &assigned,
                      vector<int> &signature, vector<probability::ObservedBoard::Delta::Change> &changes);
    template <typename Events>
    bool prepareEvent(const TemplateData::Prefix &rules, const TemplateData::Match &match, int direction, bool restriction,
                      int rows, int cols, const vector<long double> &mine, Events &data, typename Events::Event &event);
    template <typename Events, typename Count>
    void evaluate(Events &data, const Count &count, int head, long double ways,
                  vectorPool<long double>::vector output, typename Events::Blockers pending);
};

} // 命名空间 mss::winrate
