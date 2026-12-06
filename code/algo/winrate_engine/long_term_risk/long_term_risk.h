#pragma once

#include "algo/winrate_engine/long_term_risk/fifty_fifty/template_risk.h"

namespace mss {

// 查询 50-50 模板目录并计算当前盘面的长期风险。
struct LongTermRisk {
    using Config = winrate::TemplateRisk::Config;
    using Pool = winrate::TemplateRisk::Pool;
    using Result = winrate::TemplateRisk::Result;

    // 返回内置 50-50 模板目录中的模板总数。
    int templateCount();
    // 两种批量评分均覆写与盘面同尺寸的补偿表。非隐藏格、必安格和必雷格的补偿为零。
    // 同一盘面可复用 pool，换盘或概率变化后须先调用 pool.clear()。以下操作均在返回前撤回临时假设。
    // 取内置目录的前 prefix 个模板（1 至 templateCount()），每格最多计入一个方向事件。
    void coarse(Position::State &position, Position::Pool &positions, int prefix, Pool &pool, Grid<long double> &result);
    // 只评分 requested 中的盘面内行优先格号，其余格置零。列表为空时输出全零。
    // config.prefix 与 coarse 的取值范围相同，config.eventLimit 为每格最多计入的方向事件数，须为正。
    void score(Position::State &position, Position::Pool &positions, const Config &config,
               const vector<probability::ObservedBoard::CellId> &requested, Pool &pool, Grid<long double> &result);
    // 诊断盘面内的行优先格号 cell，覆写 result。config 的取值范围与 score 相同。
    // compensation 以整盘合法布局总数为分母。假定该格为雷时，body 是至少触发一个 50-50 棋形本体的条件概率，
    // restrictions[k] 是未触发本体且恰好触发 k 个 50-50 封口限制事件的条件概率。
    // 非隐藏格、必安格和必雷格的 compensation 与 body 均为零，restrictions 仅含 1。
    void analyze(Position::State &position, Position::Pool &positions, probability::ObservedBoard::CellId cell,
                 const Config &config, Result &result);
};

} // 命名空间 mss
