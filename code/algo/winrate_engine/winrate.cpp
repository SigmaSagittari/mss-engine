#include "algo/winrate_engine/winrate.h"

#include <algorithm>

#include "algo/winrate_engine/strategy/lowrisk/lowrisk.h"
#include "core/assert.h"
#include "core/compiler.h"

namespace mss {

void WinRate::Pool::clear(Position::Pool &positions) {
    anytime.clear(positions);
    recommendations.clear();
}

struct WinRate::Workspace {
    vector<winrate::LowRisk::Score> lowRisk;
    winrate::BruteForceType::Result exact;
};

MSS_NOINLINE WinRate::Workspace &WinRate::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

void WinRate::start(Position::State &position, Position::Pool &positions, const Config &config,
                    const vector<probability::ObservedBoard::CellId> &requested, Pool &pool, Result &result) {
    pool.anytime.clear(positions);
    result.engine = Result::Engine::None;
    result.completion = Result::Completion::Finished;
    result.reason = Result::Reason::None;
    result.nodes = 0;
    result.completedDepth = 0;
    result.recommendedFirst = 0;
    result.recommendedCount = 0;
    result.moves.resize(0);
    result.outcomes.data.resize(0);
    result.history.resize(0);

    auto recordSafe = [&](probability::ObservedBoard::CellId cell) { result.moves.push_back({cell, 1.0L, 0}); };
    position.basic.safeCells(recordSafe);
    const Position::ProbabilityResult probability = Position().analyzeProbability(position, positions);
    probability.boxes.frontierCells(positions.probabilities, position.structure, [&](probability::ObservedBoard::CellId cell, long double mine) {
        if (mine == 0.0L) recordSafe(cell);
    });
    if (position.basic.unknownSum != 0 && probability.boxes.tCellProbability == 0.0L) position.basic.tCells(recordSafe);
    if (result.moves.size != 0) {
        result.engine = Result::Engine::Safe;
        result.reason = Result::Reason::Safe;
        std::sort(result.moves.data, result.moves.data + result.moves.size,
                  [](const Result::Move &a, const Result::Move &b) { return a.cell < b.cell; });
        result.recommendedCount = result.moves.size;
        return;
    }

    for (int i = 0; i < (int)requested.size; ++i) {
        if (probability::Probability().mineProbability(probability.boxes, positions.probabilities, requested[i], position.board,
                                          position.basic, position.structure) == 1.0L) {
            result.completion = Result::Completion::TargetMine;
            return;
        }
    }
    if (position.remainingSafe() == 0) return;

    const span<const probability::ObservedBoard::CellId> targets(requested.data, (int)requested.size);
    if (config.exact.hasValue()) {
        winrate::BruteForceType::Result &exact = getWorkspace().exact;
        if (winrate::BruteForce().solve(position, positions, targets, *config.exact, exact)) {
            result.engine = Result::Engine::BruteForce;
            result.reason = Result::Reason::ScoreWins;
            result.nodes = exact.nodes;
            for (int i = 0; i < (int)exact.moves.size; ++i)
                result.moves.push_back({exact.moves[i].cell, (long double)exact.moves[i].wins / exact.layouts, 0});
        }
    }
    if (result.engine == Result::Engine::None) {
        if (config.anytime.hasValue()) {
            winrate::AnytimeSearch().start(position, positions, *config.anytime, targets, pool.anytime, result);
            return;
        }
        vector<winrate::LowRisk::Score> &scores = getWorkspace().lowRisk;
        winrate::LowRisk().score(position, probability, positions.probabilities, targets, scores);
        result.engine = Result::Engine::LowRisk;
        result.reason = Result::Reason::ScoreWins;
        for (int i = 0; i < (int)scores.size; ++i)
            result.moves.push_back({scores[i].cell, scores[i].safety, 0});
    }

    if (result.moves.size != 0) {
        result.recommendedCount = 1;
        for (int i = 1; i < (int)result.moves.size; ++i)
            if (result.moves[i].value > result.moves[result.recommendedFirst].value) result.recommendedFirst = i;
    }
}

void WinRate::advance(Position::State &position, Position::Pool &positions, long long nodeBudget, Pool &pool, Result &result) {
    if (result.completion == Result::Completion::Searching)
        winrate::AnytimeSearch().advance(position, positions, nodeBudget, pool.anytime, result);
}

bool WinRate::recommendAfterBasic(Position::State &position, Position::Pool &positions, const Config &config,
                                  vector<probability::ObservedBoard::CellId> &recommendations) {
    const Position::ProbabilityResult probability = Position().analyzeProbability(position, positions);
    probability.boxes.frontierCells(positions.probabilities, position.structure, [&](probability::ObservedBoard::CellId cell, long double mine) {
        if (mine == 0.0L) recommendations.push_back(cell);
    });
    if (position.basic.unknownSum != 0 && probability.boxes.tCellProbability == 0.0L)
        position.basic.tCells([&](probability::ObservedBoard::CellId cell) { recommendations.push_back(cell); });
    if (recommendations.size != 0) return false;

    if (config.exact.hasValue()) {
        winrate::BruteForceType::Result &exact = getWorkspace().exact;
        winrate::BruteForce::Config solver = *config.exact;
        solver.rootMode = winrate::BruteForce::Config::RootMode::Best;
        if (winrate::BruteForce().solve(position, positions, span<const probability::ObservedBoard::CellId>(), solver, exact)) {
            if (exact.moves.size != 0) recommendations.push_back(exact.moves[0].cell);
            return recommendations.size != 0;
        }
    }
    if (config.anytime.hasValue()) winrate::AnytimeSearch().recommend(position, positions, *config.anytime, recommendations);
    else winrate::LowRisk().recommend(position, probability, positions.probabilities, recommendations);
    return recommendations.size != 0;
}

void WinRate::recommend(Position::State &position, Position::Pool &positions, const Config &config,
                        vector<probability::ObservedBoard::CellId> &recommendations) {
    recommendations.resize(0);
    if (position.remainingSafe() == 0) return;
    position.basic.safeCells([&](probability::ObservedBoard::CellId cell) { recommendations.push_back(cell); });
    if (recommendations.size == 0) recommendAfterBasic(position, positions, config, recommendations);
}

void WinRate::recommendCached(Position::State &position, Position::Pool &positions, const Config &config,
                              Pool &pool, vector<probability::ObservedBoard::CellId> &recommendations) {
    recommendations.resize(0);
    if (position.remainingSafe() == 0) return;
    position.basic.safeCells([&](probability::ObservedBoard::CellId cell) { recommendations.push_back(cell); });
    if (recommendations.size != 0) return;

    const probability::ObservedBoard::Result &board = position.board;
    U128Hasher hasher;
    hasher.mix(board.cells.rows(), board.cells.cols(), board.totalMines);
    hasher.mixBytes(board.cells[0], board.cells.rows() * board.cells.cols());
    position.config().hash(hasher);
    hasher.mix(config.exact.hasValue(), config.anytime.hasValue());
    if (config.exact.hasValue()) hasher.mix(config.exact->layoutLimit, config.exact->threads);
    if (config.anytime.hasValue()) {
        const winrate::AnytimeSearch::Config &search = *config.anytime;
        assert_(search.recommendationBudget.hasValue(), "Anytime 单次推荐需要设置节点预算");
        hasher.mix(*search.recommendationBudget, search.rootWidth, search.secondWidth, search.deeperWidth, search.templatePrefix, search.risk.hasValue());
        if (search.risk.hasValue()) hasher.mix(search.risk->eventLimit, search.risk->coarsePrefix);
    }

    const U128 key = hasher.finalize();
    if (const probability::ObservedBoard::CellId *cached = pool.recommendations.find(key)) recommendations.push_back(*cached);
    else if (recommendAfterBasic(position, positions, config, recommendations)) pool.recommendations.emplace(key, recommendations[0]);
}

} // 命名空间 mss
