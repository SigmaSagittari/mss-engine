#pragma once

#include "algo/winrate_engine/fifty_fifty/templates/long_term_risk.h"

namespace mss {

// Forced：封闭的二选一死猜。Semi：该格为雷时形成死猜。
enum class FiftyFiftyKind { None, Forced, Semi };

struct FiftyFifty {
    struct Config {
        int prefix; // Semi 和正式 LTR 使用的模板前缀。
        int eventLimit; // 正值为模板 LTR 的事件上限，非正值关闭模板 LTR。

        int coarsePrefix;
        int coarseLimit;

        Config(int prefix, int eventLimit, int coarsePrefix, int coarseLimit)
            : prefix(prefix), eventLimit(eventLimit), coarsePrefix(coarsePrefix), coarseLimit(coarseLimit) {}

        void hash(U128Hasher &hasher) const {
            hasher.mix(prefix, eventLimit > 0);
            if (eventLimit > 0) hasher.mix(eventLimit, coarsePrefix, coarseLimit);
        }
    };

    // 盘面和概率须匹配且有解。模板前缀为 [1, FiftyFiftyData::count()]。
    FiftyFiftyKind detect(vector<ObservedBoard::CellId> &cells, const Position::State &position, const Position::ProbabilityResult &probability,
                          const Probability::Pool &probabilities, const Config &config);

    // 扫描当前盘面的正式 LTR，config.eventLimit 须为正。传入 coarse 时同时按配置计算粗 LTR。
    void prepareRisk(TemplateLongTermRisk::Result &result, Position::State &position, Position::Pool &positions,
                     const Position::ProbabilityResult &probability, Probability::Pool &probabilities,
                     const Config &config, Grid<long double> *coarse = nullptr);
};

} // 命名空间 mss
