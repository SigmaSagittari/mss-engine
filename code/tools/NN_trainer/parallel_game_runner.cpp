#include "parallel_game_runner.h"

#include "game_play.h"
#include "core/assert.h"
#include "core/compiler.h"

#include <algorithm>
#include <condition_variable>
#include <limits>
#include <memory>
#include <mutex>
#include <thread>

namespace mss::nn_trainer {

struct ParallelGameRunner::Workspace {
    InferReservoir::Input input;
};

struct ParallelGameRunner::Run {
    struct Slot {
        GamePlay::Match match;
        GamePlay::Turn turn;
        std::unique_ptr<InferReservoir::Input> observed;
        U128 seed;
        int index, bv;

        Slot() : index(0), bv(0) {}
    };

    struct Group {
        const Games &games;
        InferReservoir::Pool inference;
        const int total, capacity;
        std::unique_ptr<Slot[]> slots;
        vector<int> free, ready;
        int assigned, finished, readyHead, readyCount;
        std::mutex mutex;
        std::condition_variable available;

        Group(const Policy &policy, const Games &games, const Config &config, bool observe, int total, int capacity)
            : games(games), inference(policy, config.inference), total(total), capacity(capacity), slots(new Slot[capacity]),
              assigned(0), finished(0), readyHead(0), readyCount(0) {
            free.resize(capacity);
            ready.resize(capacity);
            for (int i = 0; i < capacity; ++i) {
                free[i] = capacity - i - 1;
                if (observe) slots[i].observed.reset(new InferReservoir::Input);
            }
        }

        int take(bool &opening) {
            std::unique_lock<std::mutex> lock(mutex);
            available.wait(lock, [&] { return readyCount || (assigned < total && free.size) || finished == total; });
            if (finished == total) return -1;
            opening = readyCount == 0;
            if (!opening) {
                const int id = ready[readyHead];
                readyHead = (readyHead + 1) % capacity;
                --readyCount;
                return id;
            }
            const int id = free[--free.size];
            slots[id].index = assigned++;
            return id;
        }

        void receive() {
            InferReservoir reservoir;
            int id;
            while (reservoir.receive(inference, id)) {
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    ready[(readyHead + readyCount) % capacity] = id;
                    ++readyCount;
                }
                available.notify_one();
            }
        }

        void release(int id) {
            bool done;
            {
                std::lock_guard<std::mutex> lock(mutex);
                free.push_back(id);
                done = ++finished == total;
            }
            if (done) available.notify_all();
            else available.notify_one();
        }
    };

    Group &group;
    int continued; // -1 表示本线程在上一事件后没有保留执行槽。

    Run(Group &group) : group(group), continued(-1) {}
};

MSS_NOINLINE ParallelGameRunner::Workspace &ParallelGameRunner::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

ParallelGameRunner::Event ParallelGameRunner::next(Run &run) {
    Run::Group &group = run.group;
    Workspace &workspace = getWorkspace();
    InferReservoir::Input &scratch = workspace.input;
    GamePlay play;
    InferReservoir reservoir;
    for (;;) {
        bool opening = false;
        const bool resumed = run.continued >= 0;
        const int id = resumed ? run.continued : group.take(opening);
        run.continued = -1;
        if (id < 0) return Finished{};
        Run::Slot &slot = group.slots[id];
        if (opening) {
            const FreshGames *fresh = std::get_if<FreshGames>(&group.games);
            const GamePlay::Opening start = fresh
                ? play.open(slot.match, fresh->endgame ? GamePlay::OpeningMode::Sample : GamePlay::OpeningMode::Match)
                : play.open(slot.match, std::get<Replay>(group.games).gameSeeds[slot.index]);
            slot.seed = start.gameSeed;
            slot.bv = start.bv;
        } else if (!resumed) {
            const int chosen = play.play(slot.match, slot.turn);
            if (slot.observed) {
                run.continued = id;
                return Decision{slot.index, slot.seed, slot.turn.candidates, *slot.observed, slot.turn.logits, chosen};
            }
        }
        InferReservoir::Input &input = slot.observed ? *slot.observed : scratch;
        if (play.nextDecision(slot.match, slot.turn, input)) {
            reservoir.submit(group.inference, id, slot.turn.candidates, input, slot.turn.logits);
            continue;
        }
        const GameResult result{slot.index, slot.seed, slot.bv, slot.match.paid(), slot.match.state() == Game::State::Won};
        group.release(id);
        return result;
    }
}

void ParallelGameRunner::runWorkers(const Policy &policy, const Games &games, const Config &config,
                                    bool reportDecisions, const std::function<void(Run &)> &worker) {
    const FreshGames *fresh = std::get_if<FreshGames>(&games);
    const long long count = fresh ? fresh->count : (long long)std::get<Replay>(games).gameSeeds.size;
    assert_(count > 0 && count <= std::numeric_limits<int>::max() && config.workers > 0, "对局数或线程数无效");
    const int workers = std::min((int)count, config.workers);
    // 候推理和已提交未收取各留一份盘面预算，工作线程另占正在推进的槽。
    const long long seats = 2LL * config.inference.maxPending + workers;
    assert_(seats > 0, "对局执行槽数量无效");
    Run::Group group(policy, games, config, reportDecisions, count, std::min(count, seats));
    std::unique_ptr<std::thread[]> threads(new std::thread[workers]);
    std::thread receiver;
    try {
        receiver = std::thread([&] { group.receive(); });
        for (int i = 0; i < workers; ++i) {
            threads[i] = std::thread([&] {
                FloatingPoint().initializeThread();
                Run run(group);
                try {
                    worker(run);
                } catch (const std::exception &error) {
                    assert_(false, error.what());
                }
            });
        }
    } catch (const std::exception &error) {
        assert_(false, error.what());
    }
    for (int i = 0; i < workers; ++i) threads[i].join();
    InferReservoir().close(group.inference);
    receiver.join();
}

} // 命名空间 mss::nn_trainer
