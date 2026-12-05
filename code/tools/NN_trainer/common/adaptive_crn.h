#pragma once

#include <algorithm>
#include <cmath>
#include <limits>

#include "algo/thrp_engine/move.h"
#include "core/compiler.h"
#include "core/datastructure/flat_hashtable.h"
#include "core/datastructure/span.h"
#include "core/datastructure/vector_pool.h"
#include "world_pool.h"

namespace mss::nn_trainer {

struct AdaptiveCrn {
    struct Job { int arm, world; };

    struct Arm {
        thrp::Move move;
        int wins, losses;
        long double sum;
        vectorPool<unsigned char>::vector records;
        mss::size_t capacity;

        Arm(thrp::Move move) : move(move), wins(0), losses(0), sum(0), records{0, 0}, capacity(0) {}

        double mean() const {
            return records.count ? (double)(sum / records.count) : std::numeric_limits<double>::quiet_NaN();
        }
    };

    struct Result {
        vector<Arm> arms;
        vectorPool<unsigned char> records;
        int calls;

        Result() : calls(0) {}

        int maps() const {
            int count = 0;
            for (int i = 0; i < (int)arms.size; ++i) count = std::max(count, (int)arms[i].records.count);
            return count;
        }
    };

    Result result;

    // 雷图池覆盖本根的整个生命期。招法按原序写入 result.arms 后开始派工。
    AdaptiveCrn(const WorldPool::Result &worlds, int budget)
        : worlds(worlds), budget(budget), prior(1), outstanding(0), priorReady(false) {}

    span<const Job> jobs() const { return {round.data, (int)round.size}; }

    // 第一轮可并行预热，之后每轮最多两条续打。空列表表示搜索结束。
    span<const Job> plan() {
        if (result.calls == budget) return {};
        const int arms = result.arms.size;
        if (result.calls == 0) {
            const int warm = worlds.enumerated ? std::min(4, (int)worlds.worlds.size) : 4;
            for (int world = 0; world < warm && (int)round.size < budget; ++world)
                for (int arm = 0; arm < arms && (int)round.size < budget; ++arm)
                    round.push_back({arm, world});
        } else {
            const int leader = best();
            if (!priorReady) {
                prior = initialVariance(leader);
                priorReady = true;
            }
            int selected = -1, world = 0;
            long double priority = -1;
            const int leaderCount = result.arms[leader].records.count;
            for (int arm = 0; arm < arms; ++arm) if (arm != leader) {
                const Pair p = pair(arm, leader);
                const int n = p.n;
                if (worlds.enumerated && n >= (int)worlds.worlds.size) continue;
                const int pending = (result.arms[arm].records.count == (unsigned int)n) + (leaderCount == n);
                const long double v = (p.m2 + 4 * prior) / (n + 3);
                const long double value = 0.5L * std::erfc(-p.mean / std::sqrt(2 * v / n)) * v / (n * (n + 1.0L) * pending);
                if (value > priority) { priority = value; selected = arm; world = n; }
            }
            if (selected >= 0) {
                // 剩一个预算且两招都缺结果时，先给当前领先招。
                if (leaderCount == world) round.push_back({leader, world});
                if (result.calls + (int)round.size < budget && result.arms[selected].records.count == (unsigned int)world)
                    round.push_back({selected, world});
            }
        }
        outcomes.resize(round.size);
        outstanding = round.size;
        return jobs();
    }

    // job 是当前计划中的下标，每条任务只回收一次。最后一条回收后按计划顺序提交整轮。
    bool receive(int job, unsigned char code) {
        outcomes[job] = code;
        if (--outstanding) return false;
        for (int i = 0; i < (int)round.size; ++i) {
            const Job &play = round[i];
            Arm &arm = result.arms[play.arm];
            assert_(arm.records.count == (unsigned int)play.world, "招法结果的雷图前缀有缺口");
            const unsigned char outcome = outcomes[i];
            append(arm, outcome);
            arm.wins += outcome != 0;
            arm.losses += outcome == 0;
            arm.sum += score(outcome, worlds.worlds[play.world].bv);
            ++result.calls;
        }
        round.resize(0);
        return true;
    }

    int best() const {
        const int longest = result.maps();
        int chosen = -1;
        for (int arm = 0; arm < (int)result.arms.size; ++arm) if (longest && result.arms[arm].records.count == (unsigned int)longest) {
            // 同一完整前缀、相同分母，平分保留较小下标。
            if (chosen < 0 || result.arms[arm].sum > result.arms[chosen].sum) chosen = arm;
        }
        return chosen;
    }

private:
    struct Pair { int n; long double mean, m2; };
    struct Workspace { vector<long double> variances; };

    const WorldPool::Result &worlds;
    const int budget;
    FlatHashTable<unsigned long long, Pair, SplitMix64Hash> pairs;
    vector<Job> round;
    // 危险：仅写回已完成的槽。整轮全部回收后才读取，容量跨轮复用。
    vector<unsigned char> outcomes;
    long double prior;
    int outstanding;
    bool priorReady;

    MSS_NOINLINE Workspace &getWorkspace() {
        static thread_local Workspace workspace;
        return workspace;
    }

    long double score(unsigned char code, int bv) {
        return code == 0 || code == 255 ? 0 : std::exp2(20.0L * (bv - code) / code);
    }

    // 危险：扩容保留旧容量块，只有 records.count 个字节有效。
    void append(Arm &arm, unsigned char code) {
        vector<unsigned char> &bytes = result.records.data;
        if ((mss::size_t)arm.records.count == arm.capacity) {
            const mss::size_t offset = bytes.size, capacity = arm.capacity ? arm.capacity * 2 : 4;
            bytes.resize(offset + capacity);
            for (int i = 0; i < (int)arm.records.count; ++i) bytes[offset + i] = bytes[arm.records.offset + i];
            arm.records.offset = offset;
            arm.capacity = capacity;
        }
        bytes[arm.records.offset + arm.records.count++] = code;
    }

    Pair pair(int a, int b) {
        const unsigned long long key = (unsigned long long)b * result.arms.size + a;
        Pair *value = pairs.find(key);
        if (!value) { pairs.emplace(key, {0, 0, 0}); value = pairs.find(key); }
        const Arm &first = result.arms[a], &second = result.arms[b];
        const int n = std::min(first.records.count, second.records.count);
        const vector<unsigned char> &bytes = result.records.data;
        while (value->n < n) {
            const int at = value->n, bv = worlds.worlds[at].bv;
            const long double difference = score(bytes[first.records.offset + at], bv) - score(bytes[second.records.offset + at], bv);
            const long double delta = difference - value->mean;
            value->mean += delta / ++value->n;
            value->m2 += delta * (difference - value->mean);
        }
        return *value;
    }

    long double initialVariance(int leader) {
        vector<long double> &variances = getWorkspace().variances;
        variances.resize(0);
        for (int arm = 0; arm < (int)result.arms.size; ++arm) if (arm != leader) {
            const Pair p = pair(arm, leader);
            if (p.n > 1 && p.m2 > 0) variances.push_back(p.m2 / (p.n - 1));
        }
        if (variances.size == 0) return 1;
        std::sort(variances.data, variances.data + variances.size);
        return std::max(1.0L, variances[variances.size / 2]);
    }
};

} // 命名空间 mss::nn_trainer
