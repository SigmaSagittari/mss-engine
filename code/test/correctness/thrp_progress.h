#pragma once

#include <iostream>

#include "algo/thrp_engine/bruteforce/strategy.h"
#include "core/assert.h"

namespace test::correctness {

inline void thrpProgress() {
    using mss::thrp::Strategy;
    using Phase = Strategy::Progress::Phase;
    using Cell = mss::probability::ObservedBoard::CellState;

    // 3×3 的隐藏区由已知雷封住，只需在其中放余下的 2 颗雷，共 36 种摆法。
    const char cells[] =
        "12333210"
        "2MMMMM20"
        "3M???M30"
        "3M???M30"
        "3M???M30"
        "2MMMMM20"
        "12333210"
        "00000000";
    mss::probability::ObservedBoard::Result board(8, 8, 18);
    for (int cell = 0; cell < 64; ++cell) {
        if (cells[cell] == 'M') board.cells[0][cell] = Cell::ForcedMine;
        else if (cells[cell] != '?') board.cells[0][cell] = (Cell)(cells[cell] - '0');
    }
    mss::Position::Pool positions;
    const mss::Position::Config positionConfig{{mss::probability::ShapeSolver::Config::Order::Auto}};
    const mss::Position::State position = mss::Position().analyze(board, positions, positionConfig);
    const Strategy::Config config{{100, 64ULL << 20}, mss::thrp::Scoring::Config::Mode::Exponential, 10'000};
    mss::DynamicBitset flags;
    flags.resize(64);
    int filtering = 0, searching = 0;
    unsigned long long queries = 0;
    mss::thrp::LayoutFilter::Progress filtered{};
    const Strategy::Result result = Strategy().solve(position, flags, 1, config,
        [&](const Strategy::Progress &progress) {
            const mss::thrp::LayoutFilter::Progress &counts = progress.filtered;
            if (progress.phase == Phase::Filtering) {
                mss::assert_(searching == 0 && progress.queries == 0, "筛选进度须先于搜索，且搜索查询数为零");
                filtered = counts;
                ++filtering;
            } else {
                mss::assert_(counts.analyzed == filtered.analyzed && counts.eligible == filtered.eligible &&
                    counts.domCalls == filtered.domCalls && counts.nodes == filtered.nodes, "搜索须沿用最终筛选统计");
                mss::assert_(progress.queries >= queries, "搜索查询数须单调递增");
                queries = progress.queries;
                ++searching;
            }
        });
    mss::assert_(filtering > 0 && searching > 0 && filtered.analyzed == 36 && filtered.eligible == result.eligible &&
        filtered.domCalls == result.domCalls && filtered.nodes == result.nodes && queries > 0 && queries == result.queries, "筛选和搜索都须报告进度，且最终计数与结果一致");
    std::cout << "ThrP progress: " << filtering << " filter events, " << searching << " search events, "
              << filtered.analyzed << " layouts, " << queries << " queries\n";
}

} // 命名空间 test::correctness
