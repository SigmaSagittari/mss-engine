#include "algo/thrp_engine/basic/java_safeeff.h"
#include "algo/winrate_engine/winrate.h"
#include "tools/NN_trainer/common/collector.h"

namespace mss::nn_trainer {

struct PolicyV1 {
    static constexpr bool batched = false;

    struct Worker {
        WinRate::Config config;
        vector<int> recommendations;

        Worker() {
            using Config = winrate::AnytimeSearch::Config;
            config.anytime = Config{6, 3, 1, 2, Config::Risk{2, 1}, 1024LL};
        }
    };
    struct Pending {};

    void signature(U128Hasher &hash) { hash.mix(1, 6, 3, 1, 2, 2, 1, 1024); }

    Solved decideFast(Worker &worker, Game &game, int, bool, Pending &) {
        Position::State &position = game.position();
        Position::Pool &pool = game.positions();
        const Position::ProbabilityResult probability = Position().analyzeProbability(position, pool);
        const thrp::Move safe = JavaSafeEff().analyze(position, pool, probability, game.flags());
        if (safe.kind != thrp::Move::Kind::None) return {safe, false};
        WinRate().recommend(position, pool, worker.config, worker.recommendations);
        return {{thrp::Move::Kind::Open, worker.recommendations[0]}, true};
    }
};

} // 命名空间 mss::nn_trainer

int main(int argc, char **argv) {
    return mss::nn_trainer::Collector<mss::nn_trainer::PolicyV1>().run(argc, argv);
}

