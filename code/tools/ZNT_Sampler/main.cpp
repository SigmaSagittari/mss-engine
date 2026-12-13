#include "algo/thrp_engine/effboard_finder/splitting/splitting.h"
#include "core/assert.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <random>
#include <thread>
#include <type_traits>

namespace mss::znt_sampler {

using Count = unsigned long long;
template <int cols, int lower, int grouped>
struct Run {
    using Core = Splitting<cols>;
    using Layout = typename Core::Layout;
    static constexpr int cells = Core::cells, mineCount = Core::mineCount, words = Core::words;
    static constexpr int maxPercent = 800, initial = Core::initial, levels = 256;
    static constexpr int maxClicks = 100 * (cells - mineCount) / lower;
    static constexpr int capacity = maxClicks + (grouped - lower) * maxClicks * (maxClicks + 1) / 200 + maxPercent - grouped + 1;

    // boards.bin 按档连续存放。雷位按行展开，低位在前，节点编号在母树内从 1 开始。
    struct Record {
        Count mines[words], seed, node, parent;
        unsigned short bv, clicks;
        unsigned char depth, binary;
        unsigned short bandLower;
    };
    static_assert(sizeof(Record) == 8 * words + 32);
    static_assert(levels <= 256);

    struct Reservoir {
        static constexpr int limit = 10000000;
        static constexpr int bands = (maxPercent - lower) / 10 + 1;
        std::deque<Record> rows[bands];
        Count seen[bands]{};
        int size;
        std::mutex lock;
        std::mt19937_64 rng;

        Reservoir(Count seed) : size((339 - lower) / 10 + 1), rng(seed) {}
        int quota(int i) const { return limit / size + (i < limit % size); }
        Count draw(Count n) { return std::uniform_int_distribution<Count>(0, n - 1)(rng); }

        void add(const Layout &board, int x, int depth, int binary, Count seed, Count node, Count parent) {
            std::lock_guard<std::mutex> guard(lock);
            int i = (x - lower) / 10;
            if (i >= size) {
                size = i + 1;
                for (int j = 0; j < size; ++j) {
                    std::deque<Record> &v = rows[j];
                    while (v.size() > Count(quota(j))) {
                        v[draw(v.size())] = v.back();
                        v.pop_back();
                    }
                }
            }
            std::deque<Record> &v = rows[i];
            Count n = ++seen[i], k = n <= Count(quota(i)) ? n - 1 : draw(n);
            if (k >= Count(quota(i))) return;
            if (k == v.size()) v.emplace_back();
            Record &r = v[k];
            r = {};
            board.mines.forEachSetBit([&](int pos) { r.mines[pos / 64] |= 1ULL << (pos % 64); });
            r.seed = seed;
            r.node = node;
            r.parent = parent;
            r.bv = board.score.bv;
            r.clicks = board.score.clicks;
            r.depth = depth;
            r.binary = binary;
            r.bandLower = lower + 10 * i;
        }

        void report(bool save) {
            std::lock_guard<std::mutex> guard(lock);
            std::ofstream data, summary;
            if (save) {
                data.open("boards.bin", std::ios::binary);
                summary.open("saved.csv");
                summary << "lower_percent,upper_exclusive,seen,saved,quota\n";
            }
            std::printf("Saved");
            for (int i = 0; i < size; ++i) {
                int x = lower + 10 * i;
                std::printf(" %d%%=%zu", x, rows[i].size());
                if (!save) continue;
                summary << x << ',' << x + 10 << ',' << seen[i] << ',' << rows[i].size() << ',' << quota(i) << '\n';
                for (const Record &r : rows[i]) data.write(reinterpret_cast<const char *>(&r), sizeof r);
            }
            std::printf("\n");
            if (save) {
                data.close();
                summary.close();
                assert_(data.good() && summary.good(), "雷图或保存数量写入失败");
            }
        }
    };

    struct Sampler {
        std::atomic<Count> liveCalls;
        int keys[capacity], size;

        Sampler() : liveCalls(0), keys{}, size(0) {
            for (int d = 1; d <= maxClicks; ++d)
                for (int b = (lower * d + 99) / 100; b <= cells - mineCount && 100 * b < grouped * d; ++b)
                    keys[size++] = (1000000 * b + d / 2) / d;
            std::sort(keys, keys + size);
            size = std::unique(keys, keys + size) - keys;
            for (int x = grouped; x <= maxPercent; ++x) keys[size++] = x * 10000;
        }

    };

    struct Moment {
        double sum, squares;
        int hits;
        Moment() : sum(0), squares(0), hits(0) {}
        void add(double p) {
            sum += p;
            squares += p * p;
            hits += p != 0;
        }
        void write(std::ofstream &out, int n) const {
            out << ',' << sum / n << ',';
            if (hits && n > 1) out << std::sqrt(std::max(0., (n * squares / sum / sum - 1) / (n - 1)));
            out << ',' << hits;
        }
    };

    int sample(Count roots, Count workers, Count first, Count domLimit) {
        using mss::assert_;
        Reservoir saved(first ^ 0x9e3779b97f4a7c15ULL);
        Sampler sampler;
        Core gates;
        assert_(!std::ifstream("STOP"), "当前输出目录已有 STOP，未启动采样");
        std::ofstream raw("trees.csv");
        raw << "seed,dom,fast";
        for (int j = 0; j < initial - 1; ++j) raw << ",gt_" << gates.gateAt(j);
        raw << ",higher_survivors,bin_weights,first_binary_node\n" << std::setprecision(17);
        assert_(raw.good(), "无法创建逐树记录");
        Moment bins[capacity], tails[capacity];
        std::atomic<Count> cursor{0};
        std::mutex lock;
        std::condition_variable finished;
        Count done = 0, total = 0, target = roots;
        auto worker = [&]() {
            Core core;
            for (;;) {
                Count id = cursor++;
                if (id >= roots) break;
                typename Core::Tree tree(first + id);
                double weights[capacity]{};
                core.run(tree, domLimit, 0, sampler.liveCalls, [] { return false; }, [&](const typename Core::Leaf &leaf) {
                    int b = leaf.board.score.bv, d = leaf.board.score.clicks;
                    if (100 * b < lower * d) return;
                    int x = 100 * b / d;
                    int key = x < grouped ? (1000000 * b + d / 2) / d : x * 10000;
                    int index = std::lower_bound(sampler.keys, sampler.keys + sampler.size, key) - sampler.keys;
                    // 每次二分比四分少除一个 2。只统计当前路径上的二分次数。
                    weights[index] += std::ldexp(1., leaf.binary - 2 * leaf.depth);
                    saved.add(leaf.board, x, leaf.depth, leaf.binary, tree.seed, leaf.node, leaf.parent);
                    return;
                });
                std::lock_guard<std::mutex> guard(lock);
                raw << first + id << ',' << tree.calls << ',' << tree.shortcuts;
                for (int j = 0; j < initial - 1; ++j) raw << ',' << tree.survivors[j];
                raw << ',';
                for (int j = initial - 1; j < levels && tree.survivors[j]; ++j)
                    raw << core.gateAt(j) << ':' << tree.survivors[j] << ';';
                raw << ',';
                double cumulative = 0;
                for (int j = sampler.size - 1; j >= 0; --j) {
                    double mass = weights[j];
                    if (mass) raw << sampler.keys[j] << ':' << mass << ';';
                    cumulative += mass;
                    bins[j].add(mass);
                    tails[j].add(cumulative);
                }
                raw << ',' << tree.firstBinary << '\n';
                total += tree.calls;
                if (++done == target) finished.notify_one();
                else if (done % 256 == 0) {
                    raw.flush();
                    assert_(raw.good(), "逐树记录写入失败");
                    std::printf("%llu / %llu trees, %llu DOM\n", done, roots, total);
                    saved.report(false);
                    std::fflush(stdout);
                }
            }
        };
        std::thread threads[64];
        using Clock = std::chrono::steady_clock;
        Clock::time_point start = Clock::now();
        std::printf("Create STOP in the output directory to finish active trees and save.\n");
        std::fflush(stdout);
        for (int i = 0; i < (int)workers; ++i) threads[i] = std::thread(worker);
        {
            std::unique_lock<std::mutex> guard(lock);
            Clock::time_point next = start + std::chrono::seconds(10);
            bool stopping = false;
            while (!finished.wait_for(guard, std::chrono::seconds(1), [&] { return done == target; })) {
                if (!stopping && std::ifstream("STOP")) {
                    // 与领取母树共用一个原子计数器，确保已领种子恰好构成连续前缀。
                    target = std::min(roots, cursor.exchange(roots));
                    stopping = true;
                    std::printf("STOP received: finishing %llu active trees, then saving.\n", target - done);
                    std::fflush(stdout);
                    if (done == target) break;
                }
                Clock::time_point now = Clock::now();
                if (now < next) continue;
                double seconds = std::chrono::duration<double>(now - start).count();
                Count calls = sampler.liveCalls.load(std::memory_order_relaxed);
                std::printf("Heartbeat %s %.0fs, %llu/%llu trees, %llu DOM, %.1f DOM/s\n",
                            stopping ? "stopping" : "running", seconds, done, target, calls, calls / seconds);
                std::fflush(stdout);
                next = now + std::chrono::seconds(10);
            }
        }
        for (int i = 0; i < (int)workers; ++i) threads[i].join();
        raw.close();
        assert_(raw.good(), "逐树记录关闭失败");
        std::printf("Saving %llu / %llu trees, %llu DOM\n", done, roots, total);
        std::fflush(stdout);
        saved.report(true);
        std::ofstream out("frequency.csv");
        out << "znt_percent,tail_p,tail_rse,tail_trees,bin_p,bin_rse,bin_trees\n" << std::setprecision(16);
        for (int i = sampler.size - 1; i >= 0; --i) {
            if (sampler.keys[i] > 3390000 && !tails[i].hits) continue;
            if (sampler.keys[i] < grouped * 10000 && !bins[i].hits && sampler.keys[i] != lower * 10000) continue;
            out << sampler.keys[i] / 10000.;
            tails[i].write(out, done);
            bins[i].write(out, done);
            out << '\n';
        }
        out.close();
        assert_(out.good(), "频率表写入失败");
        std::printf("Saved successfully: %llu trees.\n", done);
        return 0;
    }
};

} // namespace mss::znt_sampler

int main(int argc, char **argv) {
    using namespace mss::znt_sampler;
    using mss::assert_;
    auto number = [](const char *s) {
        Count value;
        const char *end = s + std::strlen(s);
        auto [ptr, ec] = std::from_chars(s, end, value);
        assert_(ec == std::errc{} && ptr == end, "参数必须是非负整数");
        return value;
    };
    assert_(argc <= 6, "参数依次为母树数、线程数、首个种子、单树降档 DOM 阈值、难度（intermediate 或 advanced）");
    Count roots = argc > 1 ? number(argv[1]) : 256;
    Count workers = argc > 2 ? number(argv[2]) : 1;
    Count first = argc > 3 ? number(argv[3]) : 202612130000ULL;
    assert_(roots >= 2 && roots <= 1000000000 && workers >= 1 && workers <= 64 && first + roots - 1 >= first, "母树数、线程数或种子范围无效");
    Count domLimit = argc > 4 ? number(argv[4]) : ~Count(0);
    if (argc == 6 && !std::strcmp(argv[5], "advanced"))
        return Run<30, 195, 200>().sample(roots, workers, first, domLimit);
    assert_(argc < 6 || !std::strcmp(argv[5], "intermediate"), "难度应为 intermediate 或 advanced");
    return Run<16, 210, 215>().sample(roots, workers, first, domLimit);
}
