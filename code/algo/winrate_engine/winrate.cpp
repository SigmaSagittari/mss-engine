#include "algo/winrate_engine/winrate.h"

#include "core/assert.h"
#include "core/compiler.h"

namespace mss {

void WinRate::Result::recommendations(vector<probability::ObservedBoard::CellId> &cells) const {
    cells.clear();
    auto collect = [&](const auto &result) {
        if (result.recommended >= 0) cells.push_back(result.moves[result.recommended].cell);
    };
    if (engine == Engine::Safe) cells = safe->cells;
    else if (engine == Engine::LowRisk) collect(*lowRisk);
    else if (engine == Engine::BruteForce) collect(*bruteForce);
    else if (engine == Engine::Anytime) collect(*anytime);
}

void WinRate::Config::hash(U128Hasher &hasher) const {
    hasher.mix(exact.hasValue(), anytime.hasValue());
    if (exact.hasValue()) exact->hash(hasher);
    if (anytime.hasValue()) anytime->hash(hasher);
}

struct WinRate::Workspace {
    winrate::BruteForce::Result exact;
};

MSS_NOINLINE WinRate::Workspace &WinRate::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

WinRate::Result::Engine WinRate::selectGuess(Position::State &position, Position::Pool &positions, const Config &config) {
    const long double ways = Position().confirmMines(position, positions).totalWays;
    if (config.exact.hasValue() && config.exact->accepts(ways)) return Result::Engine::BruteForce;
    return config.anytime.hasValue() ? Result::Engine::Anytime : Result::Engine::LowRisk;
}

void WinRate::start(Position::State &position, Position::Pool &positions, const Config &config,
                    const vector<probability::ObservedBoard::CellId> &requested, winrate::AnytimeSearch::Pool &search, Result &result) {
    result = Result();
    if (requested.size || position.remainingSafe()) {
        if (winrate::Safe().analyze(position, positions, result.safe.emplace())) {
            result.engine = Result::Engine::Safe;
        } else {
            if (Cancellation::Check().cancelled()) return;
            result.safe.clear();
            result.engine = selectGuess(position, positions, config);
        }
    }
    if (Cancellation::Check().cancelled()) return;
    if (result.engine == Result::Engine::Anytime) {
        winrate::AnytimeSearch().start(position, positions, *config.anytime, requested, search, result.anytime.emplace());
        return;
    }
    search.clear();
    if (result.engine == Result::Engine::BruteForce) {
        const bool solved = winrate::BruteForce().solve(position, positions, requested, *config.exact, result.bruteForce.emplace());
        if (!Cancellation::Check().running()) return;
        assert_(solved, "已接管的精确搜索未能完成布局枚举");
    } else if (result.engine == Result::Engine::LowRisk) {
        winrate::LowRisk().score(position, Position().analyzeProbability(position, positions), positions.probabilities,
                                 requested, result.lowRisk.emplace());
    }
}

void WinRate::advance(Position::State &position, Position::Pool &positions, long long nodeBudget, winrate::AnytimeSearch::Pool &search, Result &result) {
    if (search.searching())
        winrate::AnytimeSearch().advance(position, positions, nodeBudget, search, *result.anytime);
}

void WinRate::recommend(Position::State &position, Position::Pool &positions, const Config &config,
                        RecommendationCache *cache, vector<probability::ObservedBoard::CellId> &recommendations) {
    if (!position.remainingSafe()) {
        recommendations.clear();
        return;
    }
    if (winrate::Safe().recommend(position, positions, recommendations)) return;
    if (Cancellation::Check().cancelled()) return;
    const Result::Engine engine = selectGuess(position, positions, config);
    if (Cancellation::Check().cancelled()) return;
    U128 key;
    if (cache) {
        const probability::ObservedBoard::Result &board = position.board;
        U128Hasher hasher;
        hasher.mix(board.cells.rows(), board.cells.cols(), board.totalMines);
        hasher.mixBytes(board.cells[0], board.cells.rows() * board.cells.cols());
        config.hash(hasher);
        key = hasher.finalize();
        if (const probability::ObservedBoard::CellId *cached = cache->find(key)) {
            recommendations.push_back(*cached);
            return;
        }
    }
    if (engine == Result::Engine::BruteForce) {
        Workspace &workspace = getWorkspace();
        winrate::BruteForce::Result &exact = workspace.exact;
        winrate::BruteForce::Config solver = *config.exact;
        solver.rootMode = winrate::BruteForce::Config::RootMode::Best;
        const bool solved = winrate::BruteForce().solve(position, positions, {}, solver, exact);
        if (Cancellation::Check().cancelled()) return;
        assert_(solved, "已接管的精确搜索未能完成布局枚举");
        if (exact.recommended >= 0) recommendations.push_back(exact.moves[exact.recommended].cell);
    } else if (engine == Result::Engine::Anytime) {
        winrate::AnytimeSearch().recommend(position, positions, *config.anytime, recommendations);
    } else {
        winrate::LowRisk().recommend(position, Position().analyzeProbability(position, positions), positions.probabilities, recommendations);
    }
    if (Cancellation::Check().cancelled()) {
        recommendations.clear();
        return;
    }
    if (cache && recommendations.size) cache->emplace(key, recommendations[0]);
}

void WinRate::recommend(Position::State &position, Position::Pool &positions, const Config &config,
                        vector<probability::ObservedBoard::CellId> &recommendations) {
    recommend(position, positions, config, nullptr, recommendations);
}

void WinRate::recommendCached(Position::State &position, Position::Pool &positions, const Config &config,
                              RecommendationCache &cache, vector<probability::ObservedBoard::CellId> &recommendations) {
    recommend(position, positions, config, &cache, recommendations);
}

} // 命名空间 mss
