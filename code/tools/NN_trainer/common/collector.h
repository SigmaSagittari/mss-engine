#pragma once

#include <algorithm>
#include <atomic>
#include <bit>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <deque>
#include <exception>
#include <iostream>
#include <limits>
#include <thread>
#include <variant>

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif

#include "shards.h"

namespace mss::nn_trainer {

inline constexpr int maxBatchSize = 256;
inline std::atomic<bool> interrupted(false);
static_assert(std::atomic<bool>::is_always_lock_free);

inline void stopSignal(int) { interrupted.store(true, std::memory_order_relaxed); }

template <typename Int>
Int integer(std::string_view text, int base = 10) {
    Int value{};
    const std::from_chars_result parsed = std::from_chars(text.data(), text.data() + text.size(), value, base);
    require(parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size(), "整数参数无效");
    return value;
}

inline void mixFile(U128Hasher &hash, const fs::path &path) {
    if (path.empty()) { hash.mix(0); return; }
    std::ifstream file(path, std::ios::binary);
    require(file.is_open(), "无法读取模型或排除种子清单");
    hash.mix(fs::file_size(path));
    std::array<char, 65536> data;
    while (file.read(data.data(), data.size()) || file.gcount()) hash.mixBytes(data.data(), (std::size_t)file.gcount());
    require(file.eof(), "计算采样签名时读入失败");
}

struct Solved {
    thrp::Move move;
    bool sampleable;
};

struct NeedBatch {
    int work; // 本局面输入的候选数量，用于限制单批模型工作量。
};

using Decision = std::variant<Solved, NeedBatch>;

struct BatchTiming {
    double total, packing, inference;
    long long bindings;
};

// Policy 对象由 run 持有。Worker 和 Pending 分别由 CPU 线程和槽位独占。
template <typename Policy>
struct Collector {
    int run(int argc, char **argv) {
        try {
            Policy policy;
            const Options options(argc, argv, policy);
            if (options.help) {
                std::cout << "--seed-offset N --max-samples N [--workers N] [--roots N] [--rollouts N]\n"
                             "[--enumeration-limit N] [--out-dir DIR] [--excluded FILE] [--ordinary]\n"
                             "--verify-shards FILE_OR_DIR\n";
                if constexpr (requires { policy.help(); }) policy.help();
                return 0;
            }
            if (!options.verify.empty()) {
                const ShardReader::Summary summary = ShardReader().verify(options.verify);
                std::cout << "{\"shards\":" << summary.shards << ",\"samples\":" << summary.samples
                          << ",\"calls\":" << summary.calls << ",\"extraBytes\":" << summary.extraBytes << "}\n";
                return 0;
            }
            interrupted.store(false, std::memory_order_relaxed);
            require(std::signal(SIGINT, stopSignal) != SIG_ERR && std::signal(SIGTERM, stopSignal) != SIG_ERR, "无法注册采集器停机信号");
#ifdef SIGBREAK
            require(std::signal(SIGBREAK, stopSignal) != SIG_ERR, "无法注册控制台停机信号");
#endif
            FloatingPoint().initializeThread();
            if constexpr (requires { policy.start(); }) policy.start();
            else if constexpr (requires { policy.start(options.batchSize); }) policy.start(options.batchSize);
            collect(options, policy);
            return 0;
        } catch (const std::exception &error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }

  private:
    using Clock = std::chrono::steady_clock;
    using Move = thrp::Move;
    using Worker = typename Policy::Worker;
    using Pending = typename Policy::Pending;

    struct Options {
        fs::path out, excluded, verify;
        unsigned long long seedOffset;
        int workers, batchSize, maxSamples, rollouts, roots, enumerationLimit;
        bool highPotential, help;

        Options(int argc, char **argv, Policy &policy)
            : out("collection"), seedOffset(0), workers(std::clamp(std::thread::hardware_concurrency(), 1u, 20u)),
              batchSize(maxBatchSize), maxSamples(0), rollouts(40000), roots(256), enumerationLimit(8192),
              highPotential(true), help(false) {
            bool hasSeed = false;
            for (int i = 1; i < argc; ++i) {
                const std::string_view name(argv[i]);
                if (name == "--help" || name == "-h") { help = true; return; }
                if (name == "--ordinary") { highPotential = false; continue; }
                if constexpr (requires { policy.flag(name); }) {
                    if (policy.flag(name)) continue;
                }
                require(i + 1 < argc, "命令行参数缺少值");
                const std::string_view value(argv[++i]);
                if (name == "--out-dir") out = value;
                else if (name == "--excluded") excluded = value;
                else if (name == "--verify-shards") verify = value;
                else if (name == "--workers") workers = integer<int>(value);
                else if (name == "--max-samples") maxSamples = integer<int>(value);
                else if (name == "--rollouts") rollouts = integer<int>(value);
                else if (name == "--roots") roots = integer<int>(value);
                else if (name == "--enumeration-limit") enumerationLimit = integer<int>(value);
                else if (name == "--seed-offset") {
                    const bool hex = value.starts_with("0x") || value.starts_with("0X");
                    seedOffset = integer<unsigned long long>(hex ? value.substr(2) : value, hex ? 16 : 10);
                    hasSeed = true;
                } else {
                    if constexpr (Policy::batched) {
                        if (name == "--batch-size") { batchSize = integer<int>(value); continue; }
                    }
                    if constexpr (requires { policy.option(name, value); }) {
                        if (policy.option(name, value)) continue;
                    }
                    require(false, "未知参数 " + std::string(name));
                }
            }
            if (!verify.empty()) return;
            require(workers > 0 && workers <= maxBatchSize && batchSize > 0 && batchSize <= maxBatchSize, "线程数或批大小越界");
            require(rollouts > 0 && roots > 0 && enumerationLimit >= 0, "rollouts、roots 须为正数，enumeration-limit 须为非负数");
            require(roots <= std::numeric_limits<int>::max() / 3, "roots 超出槽位索引范围");
            require(hasSeed && maxSamples > 0, "采样需提供 --seed-offset 和 --max-samples");
        }
    };


    // 兼容原采样器 random.Random(int_seed).randrange(n) 的轨迹蓄水池。
    struct ReservoirRandom {
        static constexpr unsigned int period = 624;
        std::array<std::uint32_t, period> state;
        unsigned int next;

        ReservoirRandom() : next(period) {}

        void seed(U128 value) {
            const std::uint32_t key[]{(std::uint32_t)value.lo, (std::uint32_t)(value.lo >> 32),
                                      (std::uint32_t)value.hi, (std::uint32_t)(value.hi >> 32)};
            unsigned int count = 4;
            while (count > 1 && key[count - 1] == 0) --count;
            state[0] = 19650218u;
            for (unsigned int i = 1; i < period; ++i)
                state[i] = 1812433253u * (state[i - 1] ^ (state[i - 1] >> 30)) + i;
            unsigned int i = 1, j = 0;
            const auto advance = [&] {
                if (++i == period) {
                    state[0] = state[period - 1];
                    i = 1;
                }
            };
            for (unsigned int k = 0; k < period; ++k) {
                state[i] = (state[i] ^ ((state[i - 1] ^ (state[i - 1] >> 30)) * 1664525u)) + key[j] + j;
                advance();
                if (++j == count) j = 0;
            }
            for (unsigned int k = 1; k < period; ++k) {
                state[i] = (state[i] ^ ((state[i - 1] ^ (state[i - 1] >> 30)) * 1566083941u)) - i;
                advance();
            }
            state[0] = 0x80000000u;
            next = period;
        }

        std::uint32_t word() {
            if (next == period) {
                for (unsigned int i = 0; i < period; ++i) {
                    const std::uint32_t pair = (state[i] & 0x80000000u) | (state[(i + 1) % period] & 0x7fffffffu);
                    state[i] = state[(i + 397) % period] ^ (pair >> 1) ^ (pair & 1 ? 0x9908b0dfu : 0u);
                }
                next = 0;
            }
            std::uint32_t value = state[next++];
            value ^= value >> 11;
            value ^= (value << 7) & 0x9d2c5680u;
            value ^= (value << 15) & 0xefc60000u;
            return value ^ (value >> 18);
        }

        int below(int count) {
            const unsigned int bound = count;
            const unsigned int shift = 32 - std::bit_width(bound);
            unsigned int value;
            do value = word() >> shift; while (value >= bound);
            return (int)value;
        }
    };

    struct Interrupted {};


    struct Snapshot {
        probability::ObservedBoard::Result board;
        DynamicBitset flags;

        Snapshot(const Sample &sample) : board(16, 16, 40) { GameRunner().restore(sample.view, board, flags); }
    };

    struct Trajectory {
        unsigned long long ordinal;
        std::vector<Sample> samples;
        std::vector<Move> moves;
    };

    struct MainRun {
        Trajectory trajectory;
        std::shared_ptr<const std::vector<Move>> replay;
        U128 seed;
        ReservoirRandom random;
        int seen;

        MainRun(unsigned long long ordinal, const std::shared_ptr<const std::vector<Move>> &replay, U128 seed)
            : trajectory{ordinal, {}, {}}, replay(replay), seed(seed), seen(0) {
            random.seed({seed.lo ^ 0x21aa57c3711feb8fULL, seed.hi});
        }
    };

    struct RootRun {
        Sample sample;
        const bool lastInGame;
        const std::shared_ptr<const std::vector<Move>> replay;
        const Snapshot root;
        std::unique_ptr<WorldPool::Sampler> sampler;
        WorldPool::Result worlds;
        AdaptiveCrn crn;
        int dispatched;
        bool initialized, done;

        RootRun(Sample &retained, bool lastInGame, const std::shared_ptr<const std::vector<Move>> &replay, int budget)
            : sample{retained.seed, retained.gameOrdinal, retained.bv, retained.paid, retained.anchor, retained.view, {}, {}},
              lastInGame(lastInGame), replay(replay), root(sample), crn(worlds, budget), dispatched(0), initialized(false), done(false) {
            sample.arms.swap(retained.arms);
            sample.extra.swap(retained.extra);
        }
    };

    struct ReadyRoot { RootRun *root; };
    struct ReadyMain { int slot; };
    struct Terminal { int slot; unsigned char code; };
    using Event = std::variant<ReadyRoot, ReadyMain, Terminal>;

    struct Work {
        enum class Kind { Main, Prepare, Start, Advance };
        Kind kind;
        int slot, paid;
        unsigned long long gameOrdinal;
        Move move;
        WorldPool::World world;
        const Snapshot *root;
        std::shared_ptr<const std::vector<Move>> replay;
        RootRun *sampling;

        Work(Kind kind) : kind(kind), slot(0), paid(0), gameOrdinal(0), world{}, root(nullptr), sampling(nullptr) {}
    };

    struct Slot {
        std::unique_ptr<Game> game;
        std::unique_ptr<MainRun> main;
        Pending input;
        int offset, bv, batchWork;

        Slot() : offset(0), bv(0), batchWork(0) {}
        int paid() const { return offset + game->clicks(); }
        int limit() const { return main ? std::numeric_limits<int>::max() : bv - offset; }
    };


    struct Engine {
        struct CpuTiming {
            Clock::duration prepare, start, advance;
            long long rollouts;

            CpuTiming() : prepare{}, start{}, advance{}, rollouts(0) {}
        };

        const Options &args;
        const std::unordered_set<U128, mss::U128Hash> &excluded;
        Policy &policy;
        BatchTiming batchTiming;
        std::vector<Slot> state;
        std::atomic<bool> stopped;
        std::atomic<int> active, gpuPending;
        long long batches, inputs, fullBatches;
        int peakBatch;
        std::mutex workMutex, eventMutex, gpuMutex;
        std::condition_variable workReady, eventReady, gpuReady;
        std::deque<Work> work;
        std::deque<Event> events;
        std::deque<int> pending;
        std::vector<CpuTiming> cpuTimes;
        std::vector<std::thread> workers;
        std::thread gpu;
        std::exception_ptr failure;

        Engine(const Options &args, const std::unordered_set<U128, U128Hash> &excluded, Policy &policy)
            : args(args), excluded(excluded), policy(policy), batchTiming{}, state(std::max(1024, args.roots * 3)),
              stopped(false), active(0), gpuPending(0), batches(0), inputs(0), fullBatches(0), peakBatch(0),
              cpuTimes(args.workers) {
            try {
                for (int i = 0; i < args.workers; ++i) workers.emplace_back([this, i] { cpuLoop(cpuTimes[i]); });
                if constexpr (Policy::batched) gpu = std::thread([this] { gpuLoop(); });
            } catch (...) {
                close();
                throw;
            }
        }

        ~Engine() { close(); }

        bool stopping() const { return stopped.load() || interrupted.load(std::memory_order_relaxed); }

        void stopWorkers() {
            {
                std::scoped_lock lock(workMutex, gpuMutex);
                stopped.store(true);
            }
            workReady.notify_all();
            gpuReady.notify_all();
        }

        void close() {
            stopWorkers();
            for (std::thread &worker : workers) if (worker.joinable()) worker.join();
            if (gpu.joinable()) gpu.join();
        }

        void fail() {
            {
                std::lock_guard lock(eventMutex);
                if (!failure) failure = std::current_exception();
            }
            stopWorkers();
            eventReady.notify_all();
        }

        void submit(std::vector<Work> &tasks) {
            if (tasks.empty()) return;
            int started = 0;
            for (const Work &task : tasks) started += task.kind == Work::Kind::Main || task.kind == Work::Kind::Start;
            if (started) active.fetch_add(started);
            {
                std::lock_guard lock(workMutex);
                for (Work &task : tasks) work.push_back(std::move(task));
            }
            workReady.notify_all();
        }

        void report(Event event) {
            {
                std::lock_guard lock(eventMutex);
                events.push_back(event);
            }
            eventReady.notify_one();
        }

        void next(std::deque<Event> &ready) {
            std::unique_lock lock(eventMutex);
            for (;;) {
                if (failure) std::rethrow_exception(failure);
                if (interrupted.load(std::memory_order_relaxed)) throw Interrupted{};
                if (!events.empty()) {
                    ready.swap(events);
                    return;
                }
                eventReady.wait_for(lock, std::chrono::milliseconds(25));
            }
        }

        void cpuLoop(CpuTiming &total) {
            CpuTiming cpu;
            try {
                mss::FloatingPoint().initializeThread();
                Worker worker;
                for (;;) {
                    Work task{Work::Kind::Main};
                    {
                        std::unique_lock lock(workMutex);
                        workReady.wait(lock, [&] { return stopped.load() || !work.empty(); });
                        if (stopping()) break;
                        task = std::move(work.front());
                        work.pop_front();
                    }
                    if (task.kind == Work::Kind::Prepare) {
                        const Clock::time_point begin = Clock::now();
                        prepare(worker, *task.sampling);
                        cpu.prepare += Clock::now() - begin;
                        continue;
                    }
                    Slot &slot = state[task.slot];
                    if (task.kind == Work::Kind::Main) {
                        if (!startMain(slot, task.gameOrdinal, task.replay)) break;
                    } else if (task.kind == Work::Kind::Start) {
                        const Clock::time_point begin = Clock::now();
                        startRollout(slot, *task.root, task.world, task.paid);
                        GameRunner().apply(*slot.game, task.move, slot.limit());
                        cpu.start += Clock::now() - begin;
                    }
                    const Clock::time_point begin = Clock::now();
                    if constexpr (Policy::batched) if (task.kind == Work::Kind::Advance) {
                        const Move move = policy.finishBatch(worker, *slot.game, (bool)slot.main, slot.input);
                        play(worker, slot, {move, true});
                    }
                    advance(worker, slot, task.slot, cpu);
                    cpu.advance += Clock::now() - begin;
                }
            } catch (...) { fail(); }
            total = cpu;
        }

        void gpuLoop() {
            try {
                std::vector<int> batchSlots;
                std::vector<Pending *> batch;
                std::vector<Work> replies;
                batchSlots.reserve(args.batchSize);
                batch.reserve(args.batchSize);
                replies.reserve(args.batchSize);
                for (;;) {
                    batchSlots.clear();
                    batch.clear();
                    {
                        std::unique_lock lock(gpuMutex);
                        gpuReady.wait(lock, [&] { return stopped.load() || !pending.empty(); });
                        if (stopping()) return;
                        const int available = pending.size();
                        if (available < std::min(args.batchSize, active.load())) {
                            lock.unlock();
                            // 用短自旋接住正在准备的输入，避免 Windows 的毫秒定时器唤醒延迟。
                            const Clock::time_point deadline = Clock::now() + std::chrono::microseconds(150);
                            for (;;) {
                                const int queued = gpuPending.load(std::memory_order_relaxed);
                                if (queued >= std::min(args.batchSize, active.load()) || stopping() || Clock::now() >= deadline) break;
#if defined(__x86_64__) || defined(_M_X64)
                                _mm_pause();
#else
                                std::this_thread::yield();
#endif
                            }
                            lock.lock();
                        }
                        if (stopping()) return;
                        int arms = 0;
                        int countReady = std::min((int)pending.size(), args.batchSize);
                        // 仅聚合已就绪的局面，按策略指定的粒度聚成可复用的输入形状。
                        const int multiple = policy.batchMultiple();
                        if (countReady >= 2 * multiple && countReady < args.batchSize && active.load() > (int)pending.size())
                            countReady -= countReady % multiple;
                        while ((int)batchSlots.size() < countReady) {
                            Slot &slot = state[pending.front()];
                            if (!batchSlots.empty() && arms + slot.batchWork > Policy::maxBatchWork) break;
                            arms += slot.batchWork;
                            batchSlots.push_back(pending.front());
                            batch.push_back(&slot.input);
                            pending.pop_front();
                        }
                        gpuPending.store(pending.size(), std::memory_order_relaxed);
                    }
                    batchTiming = policy.evaluateBatch({batch.data(), (int)batch.size()});
                    ++batches;
                    inputs += batch.size();
                    fullBatches += (int)batch.size() == args.batchSize;
                    peakBatch = std::max(peakBatch, (int)batch.size());
                    replies.clear();
                    for (int index : batchSlots) replies.emplace_back(Work::Kind::Advance).slot = index;
                    submit(replies);
                }
            } catch (...) { fail(); }
        }


        void startRollout(Slot &slot, const Snapshot &root, const WorldPool::World &world, int paid) {
            slot.game = GameRunner().fork(root.board, root.flags, world);
            slot.offset = paid - slot.game->clicks();
            slot.bv = world.bv;
        }

        bool startMain(Slot &slot, unsigned long long ordinal, const std::shared_ptr<const std::vector<Move>> &replay) {
            GameRunner::Opening opening = GameRunner().open(ordinal, args.seedOffset, args.highPotential, excluded, [&] { return stopping(); });
            if (!opening.game) return false;
            slot.main = std::make_unique<MainRun>(ordinal, replay, opening.seed);
            slot.game.reset(opening.game.release());
            slot.offset = 0;
            slot.bv = opening.bv;
            return true;
        }

        void retain(Worker &worker, Slot &slot, const Move &move) {
            MainRun &main = *slot.main;
            ++main.seen;
            const int place = main.seen <= 2 ? main.seen - 1 : main.random.below(main.seen);
            if (place >= 2) return;
            std::vector<Sample> &samples = main.trajectory.samples;
            if (place == (int)samples.size()) samples.emplace_back();
            Sample &sample = samples[place];
            sample.seed = main.seed;
            sample.gameOrdinal = main.trajectory.ordinal;
            sample.bv = slot.bv;
            sample.paid = slot.paid();
            sample.anchor = move;
            GameRunner().view(*slot.game, sample.view);
            sample.extra.clear();
            if constexpr (requires { policy.prepareRoot(worker, *slot.game, slot.input, sample); })
                policy.prepareRoot(worker, *slot.game, slot.input, sample);
            else GameRunner().rootCandidates(*slot.game, move, sample.arms);
        }

        void play(Worker &worker, Slot &slot, const Solved &choice) {
            if (slot.main) {
                MainRun &main = *slot.main;
                if (main.replay) {
                    const int index = main.trajectory.moves.size();
                    require(index < (int)main.replay->size() && (*main.replay)[index] == choice.move, "主轨迹回放招法不符");
                }
                if (choice.sampleable) retain(worker, slot, choice.move);
                main.trajectory.moves.push_back(choice.move);
            }
            GameRunner().apply(*slot.game, choice.move, slot.limit());
        }

        void advance(Worker &worker, Slot &slot, int index, CpuTiming &cpu) {
            Game &game = *slot.game;
            const bool main = (bool)slot.main;
            while (game.state() == Game::State::Running && (main || slot.paid() <= slot.bv)) {
                if (stopping()) return;
                if constexpr (Policy::batched) {
                    const Decision decision = policy.decideFast(worker, game, slot.paid(), main, slot.input);
                    if (const Solved *solved = std::get_if<Solved>(&decision)) {
                        play(worker, slot, *solved);
                        continue;
                    }
                    if (main && slot.main->replay) {
                        const std::vector<Move> &moves = *slot.main->replay;
                        const int index = slot.main->trajectory.moves.size();
                        require(index < (int)moves.size(), "主轨迹回放提前用完");
                        play(worker, slot, {moves[index], true});
                        continue;
                    }
                    slot.batchWork = std::get<NeedBatch>(decision).work;
                    {
                        std::lock_guard lock(gpuMutex);
                        pending.push_back(index);
                        gpuPending.store(pending.size(), std::memory_order_relaxed);
                    }
                    gpuReady.notify_one();
                    return;
                } else play(worker, slot, policy.decideFast(worker, game, slot.paid(), main, slot.input));
            }
            const unsigned char code = GameRunner().outcome(game, slot.paid(), slot.bv);
            slot.game.reset();
            --active;
            if constexpr (Policy::batched) gpuReady.notify_one();
            if (!main) {
                ++cpu.rollouts;
                report(Terminal{index, code});
                return;
            }
            Trajectory &trajectory = slot.main->trajectory;
            if (slot.main->replay) require(trajectory.moves == *slot.main->replay, "主轨迹回放提前结束");
            std::sort(trajectory.samples.begin(), trajectory.samples.end(), [](const Sample &a, const Sample &b) { return a.paid < b.paid; });
            // 槽位由调度线程接收，读完轨迹后才归还给工作线程。
            report(ReadyMain{index});
        }

        void prepare(Worker &worker, RootRun &run) {
            if (!run.initialized) {
                run.sampler = std::make_unique<WorldPool::Sampler>(run.root.board, GameRunner().positionConfig(), run.worlds);
                WorldPool::Sampler &sampler = *run.sampler;
                if constexpr (requires { policy.writeExtra(worker, run.sample, sampler.position, sampler.positions, run.root.flags); })
                    policy.writeExtra(worker, run.sample, sampler.position, sampler.positions, run.root.flags);
                if (!WorldPool().prepare(sampler, args.enumerationLimit, args.highPotential, run.sample.seed, run.sample.paid, [&] { return stopping(); })) return;
                if (run.worlds.enumerated) {
                    require(run.worlds.worlds.size > 0, "枚举根没有相容雷图");
                    run.sampler.reset();
                }
                for (const GameRunner::Candidate &arm : run.sample.arms)
                    if (arm.alive) run.crn.result.arms.push_back(AdaptiveCrn::Arm(arm.move));
                require(run.crn.result.arms.size > 0, "采样根没有存活招法");
                run.initialized = true;
            }
            const span<const AdaptiveCrn::Job> jobs = run.crn.plan();
            if (!jobs.size) run.sampler.reset();
            else if (!run.worlds.enumerated && jobs[jobs.size - 1].world >= (int)run.worlds.worlds.size) {
                const int start = run.worlds.worlds.size;
                const int count = start + std::min(4, args.rollouts - start);
                require(jobs[jobs.size - 1].world < count, "预抽图未覆盖本轮需要的世界");
                if (!WorldPool().ensure(*run.sampler, count, args.highPotential, run.sample.seed, run.sample.paid, [&] { return stopping(); })) return;
            }
            report(ReadyRoot{&run});
        }
    };

    std::string signature(const Options &args, Policy &policy) {
        U128Hasher hash;
        hash.mix(1, args.seedOffset, args.rollouts, args.enumerationLimit, args.highPotential);
        if constexpr (Policy::batched) hash.mix(args.batchSize);
        mixFile(hash, args.excluded);
        policy.signature(hash);
        const U128 sum = hash.finalize();
        return hex(sum.hi) + hex(sum.lo);
    }


    void collect(const Options &args, Policy &policy) {
        std::unordered_set<U128, mss::U128Hash> excluded;
        if (!args.excluded.empty()) {
            std::ifstream seeds(args.excluded);
            require((bool)seeds, "无法读入种子排除清单");
            for (std::string value; seeds >> value;) {
                require(value.size() == 32, "排除种子应为 32 位十六进制数");
                const std::string_view seed(value);
                excluded.insert({integer<unsigned long long>(seed.substr(16), 16), integer<unsigned long long>(seed.substr(0, 16), 16)});
            }
        }
        Shards shards(args.out, args.seedOffset, signature(args, policy), args.rollouts);
        const Cursor resume = shards.current;
        std::cout << "resume " << resume.samples << '/' << args.maxSamples << " next-game " << resume.nextGame
                  << " workers " << args.workers << " roots " << args.roots << " rollouts " << args.rollouts << '\n' << std::flush;
        if (resume.samples >= args.maxSamples) {
            std::cout << "{\"startingSamples\":" << resume.samples << ",\"finishedSamples\":" << resume.samples
                      << ",\"rollouts\":0,\"interrupted\":false}\n";
            return;
        }

        struct Source {
            unsigned long long ordinal;
            std::vector<Sample> samples;
            std::shared_ptr<const std::vector<Move>> replay;
            int next;
            bool complete;

            Source(unsigned long long ordinal) : ordinal(ordinal), next(0), complete(false) {}
        };
        struct Assignment { RootRun *root; int play; };
        // 工作线程归还结果前，根由此队列持有。队列头完成后才推进游标。
        std::deque<std::unique_ptr<RootRun>> roots;
        const Clock::time_point start = Clock::now();
        Engine engine(args, excluded, policy);
        std::deque<Source> sources;
        std::deque<RootRun *> ready;
        const int slots = (int)engine.state.size();
        std::vector<Assignment> assigned(slots);
        std::vector<int> free;
        std::vector<Work> tasks;
        std::deque<Event> events;
        free.reserve(slots);
        tasks.reserve(slots);
        for (int slot = slots - 1; slot >= 0; --slot) free.push_back(slot);
        const int sourceLimit = std::min(16, args.workers);
        unsigned long long nextGame = resume.nextGame;
        long long rollouts = 0;
        int enumerated = 0, maxResidents = 0, maxActive = 0;

        const auto prepare = [&](RootRun &root) {
            tasks.emplace_back(Work::Kind::Prepare).sampling = &root;
        };

        const auto admit = [&] {
            const int limit = std::min(args.roots, args.maxSamples - shards.current.samples);
            while (!sources.empty() && sources.front().complete) {
                Source &source = sources.front();
                std::vector<Sample> &samples = source.samples;
                while (source.next < (int)samples.size() && (int)roots.size() < limit) {
                    Sample &sample = samples[source.next++];
                    roots.push_back(std::make_unique<RootRun>(sample, source.next == (int)samples.size(), source.replay, args.rollouts));
                    prepare(*roots.back());
                }
                if (source.next != (int)samples.size()) break;
                if (roots.empty() && samples.empty()) {
                    shards.current.nextGame = source.ordinal + 1;
                    shards.current.afterPaid = -1;
                    shards.current.replay.clear();
                }
                sources.pop_front();
            }
            maxResidents = std::max(maxResidents, (int)roots.size());
        };

        const auto dispatch = [&] {
            // 并行推进源盘，按盘号接纳蓄水池样本。
            const int needed = args.maxSamples - shards.current.samples - (int)roots.size();
            while ((int)sources.size() < std::min(sourceLimit, needed) && !free.empty()) {
                Work &task = tasks.emplace_back(Work::Kind::Main);
                task.slot = free.back();
                free.pop_back();
                task.gameOrdinal = nextGame++;
                if (task.gameOrdinal == resume.nextGame && !resume.replay.empty())
                    task.replay = std::make_shared<const std::vector<Move>>(resume.replay);
                sources.emplace_back(task.gameOrdinal);
            }
            while (!free.empty() && !ready.empty()) {
                RootRun &root = *ready.front();
                ready.pop_front();
                const int slot = free.back();
                free.pop_back();
                const int job = root.dispatched++;
                const mss::span<const AdaptiveCrn::Job> jobs = root.crn.jobs();
                const AdaptiveCrn::Job &play = jobs[job];
                assigned[slot] = {&root, job};
                Work &task = tasks.emplace_back(Work::Kind::Start);
                task.slot = slot;
                task.root = &root.root;
                task.paid = root.sample.paid;
                task.world = root.worlds.worlds[play.world];
                task.move = root.crn.result.arms[play.arm].move;
                if (root.dispatched < jobs.size) ready.push_back(&root);
            }
            maxActive = std::max(maxActive, slots - (int)free.size());
            engine.submit(tasks);
            tasks.clear();
        };

        try {
            while (shards.current.samples < args.maxSamples) {
                while (!roots.empty() && roots.front()->done && shards.current.samples < args.maxSamples) {
                    const RootRun &root = *roots.front();
                    rollouts += root.crn.result.calls;
                    enumerated += root.worlds.enumerated;
                    if (shards.append(root.sample, root.worlds, root.crn.result, root.lastInGame, *root.replay)) {
                        const double elapsed = std::chrono::duration<double>(Clock::now() - start).count();
                        const int done = shards.current.samples, added = done - resume.samples;
                        const double rps = elapsed > 0 ? rollouts / elapsed : 0;
                        const double eta = added > 0 ? elapsed * (args.maxSamples - done) / added : 0;
                        char line[192];
                        if (eta >= 3600.0) {
                            std::snprintf(line, sizeof(line), "shard %06d | %d/%d (%.1f%%) | game %llu | %.0f roll/s | enum %d/%d | eta %.1fh\n",
                                          shards.saved.shards - 1, done, args.maxSamples, 100.0 * done / args.maxSamples,
                                          root.sample.gameOrdinal, rps, enumerated, added, eta / 3600.0);
                        } else {
                            std::snprintf(line, sizeof(line), "shard %06d | %d/%d (%.1f%%) | game %llu | %.0f roll/s | enum %d/%d | eta %.1fm\n",
                                          shards.saved.shards - 1, done, args.maxSamples, 100.0 * done / args.maxSamples,
                                          root.sample.gameOrdinal, rps, enumerated, added, eta / 60.0);
                        }
                        std::cout << line << std::flush;
                    }
                    roots.pop_front();
                }
                if (interrupted.load(std::memory_order_relaxed)) throw Interrupted{};
                if (shards.current.samples == args.maxSamples) break;
                admit();
                dispatch();

                engine.next(events);
                for (Event &event : events) {
                    if (const ReadyRoot *prepared = std::get_if<ReadyRoot>(&event)) {
                        RootRun &root = *prepared->root;
                        root.done = root.crn.jobs().size == 0;
                        if (!root.done) ready.push_back(&root);
                    } else if (ReadyMain *finished = std::get_if<ReadyMain>(&event)) {
                        Slot &slot = engine.state[finished->slot];
                        Trajectory &trajectory = slot.main->trajectory;
                        const unsigned long long ordinal = trajectory.ordinal;
                        require(!sources.empty() && ordinal >= sources.front().ordinal && ordinal - sources.front().ordinal < sources.size(),
                                "主轨迹结果超出预取范围");
                        Source &source = sources[ordinal - sources.front().ordinal];
                        require(!source.complete, "主轨迹重复完成");
                        const std::shared_ptr<std::vector<Move>> replay = std::make_shared<std::vector<Move>>();
                        replay->swap(trajectory.moves);
                        source.replay = replay;
                        if (ordinal == resume.nextGame && resume.afterPaid >= 0) {
                            const std::vector<Sample>::const_iterator at = std::find_if(trajectory.samples.begin(), trajectory.samples.end(),
                                                         [&](const Sample &sample) { return sample.paid == resume.afterPaid; });
                            require(at != trajectory.samples.end(), "重启主轨迹找不到游标位置");
                            source.next = at - trajectory.samples.begin() + 1;
                        }
                        source.samples.swap(trajectory.samples);
                        source.complete = true;
                        slot.main.reset();
                        free.push_back(finished->slot);
                    } else {
                        const Terminal &terminal = std::get<Terminal>(event);
                        Assignment &assignment = assigned[terminal.slot];
                        require(assignment.root, "收到空槽位的走棋结果");
                        if (assignment.root->crn.receive(assignment.play, terminal.code)) {
                            assignment.root->dispatched = 0;
                            prepare(*assignment.root);
                        }
                        assignment.root = nullptr;
                        free.push_back(terminal.slot);
                    }
                }
                events.clear();
            }
        } catch (const Interrupted &) {}
        engine.close();
        shards.flush();
        const double seconds = std::chrono::duration<double>(Clock::now() - start).count();
        typename Engine::CpuTiming cpu;
        for (const typename Engine::CpuTiming &worker : engine.cpuTimes) {
            cpu.prepare += worker.prepare;
            cpu.start += worker.start;
            cpu.advance += worker.advance;
            cpu.rollouts += worker.rollouts;
        }
        std::cout << "{\"startingSamples\":" << resume.samples << ",\"finishedSamples\":" << shards.current.samples
                  << ",\"seconds\":" << seconds << ",\"batches\":" << engine.batches << ",\"inputs\":" << engine.inputs
                  << ",\"batchSeconds\":" << engine.batchTiming.total << ",\"packingSeconds\":" << engine.batchTiming.packing
                  << ",\"inferenceSeconds\":" << engine.batchTiming.inference << ",\"bindings\":" << engine.batchTiming.bindings
                  << ",\"prepareSeconds\":" << std::chrono::duration<double>(cpu.prepare).count()
                  << ",\"startSeconds\":" << std::chrono::duration<double>(cpu.start).count()
                  << ",\"advanceSeconds\":" << std::chrono::duration<double>(cpu.advance).count()
                  << ",\"executedRollouts\":" << cpu.rollouts << ",\"rollouts\":" << rollouts << ",\"enumerated\":" << enumerated << ",\"maxResidents\":" << maxResidents
                  << ",\"maxActiveSlots\":" << maxActive << ",\"peakBatch\":" << engine.peakBatch
                  << ",\"fullBatches\":" << engine.fullBatches << ",\"interrupted\":"
                  << (interrupted.load() ? "true" : "false") << "}" << std::endl;
    }
};

} // 命名空间 mss::nn_trainer
