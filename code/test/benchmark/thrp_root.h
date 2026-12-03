#pragma once

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <thread>

#include "algo/thrp_engine/dom/dom.h"
#include "algo/thrp_engine/basic/java_safeeff.h"
#include "algo/winrate_engine/winrate.h"
#include "core/algorithm/neighbors.h"
#include "game/game.h"
#include "core/compiler.h"

namespace test::benchmark {

struct ThrPRoot {
    using Cell = mss::probability::ObservedBoard::CellState;
    using Bits = mss::bitMask<4>;
    struct Config {
        const char *directory;
        int workers;
        bool highPotential;
        std::uint64_t seed;
        int rollouts;
        std::size_t enumerationLimit;
        mss::Position::Config position;
        mss::WinRate::Config policy;
    };
    struct World { Bits mines; int bv; };
    struct Arm {
        mss::thrp::Move move;
        int wins, losses;
        long double sum;
        mss::vectorPool<unsigned char>::vector records;
        std::size_t capacity;
        Arm(mss::thrp::Move move) : move(move), wins(0), losses(0), sum(0), records{0, 0}, capacity(0) {}
    };
    struct Pair { int n; long double mean, m2; };
    struct Result {
        mss::vector<World> worlds;
        mss::vector<mss::U128> seeds;
        mss::vector<Arm> arms;
        mss::vectorPool<unsigned char> records;
        mss::FlatHashTable<std::uint64_t, Pair, mss::SplitMix64Hash> pairs;
        mss::U128 drawSeed;
        bool enumerated;
        int calls;
        Result(mss::U128 seed, bool enumerated) : drawSeed(seed), enumerated(enumerated), calls(0) {}
    };
    struct Episode {
        enum class State { Running, Won, Lost };
        Bits mines;
        mss::Position::Pool positions;
        mss::Position::State position;
        mss::DynamicBitset flags;
        int paid, remainingSafe;
        State state;
        Episode(const Bits &mines, const mss::probability::ObservedBoard::Result &view, const mss::DynamicBitset &flags,
                int paid, const Config &config)
            : mines(mines), position(mss::Position().analyze(view, positions, config.position)), flags(flags),
              paid(paid), remainingSafe(216), state(State::Running) {
            for (int cell = 0; cell < 256; ++cell) remainingSafe -= mss::probability::ObservedBoard().isNumber(view.cells[0][cell]);
            if (remainingSafe == 0) state = State::Won;
        }
        Episode(const Bits &mines, const Config &config)
            : mines(mines), position(mss::Position().analyze(mss::probability::ObservedBoard::Result(16, 16, 40), positions, config.position)),
              paid(0), remainingSafe(216), state(State::Running) { flags.resize(256); }
    };
    struct Workspace {
        mss::vector<int> queue;
        mss::vector<char> seen, covered;
        mss::vector<mss::probability::ObservedBoard::Delta::Change> changes;
        mss::vector<long double> variances;
        mss::Grid<char> layout, digits;
        struct Enumeration {
            mss::vector<mss::probability::ShapeSolver::Assignments> assignments;
            mss::vector<int> freeCells, suffixMin, suffixMax;
        } enumeration;
    };
    MSS_NOINLINE Workspace &getWorkspace() {
        static thread_local Workspace workspace;
        return workspace;
    }
    Bits mask(const mss::Grid<char> &layout) {
        Bits bits;
        for (int cell = 0; cell < 256; ++cell) if (layout[0][cell]) bits.set(cell);
        return bits;
    }
    int threeBV(const mss::Grid<char> &layout) {
        Workspace &workspace = getWorkspace();
        mss::Grid<char> &digits = workspace.digits;
        digits.resize(16, 16, 0);
        mss::vector<char> &seen = workspace.seen, &covered = workspace.covered;
        seen.resize(256); covered.resize(256);
        std::fill_n(seen.data, 256, 0); std::fill_n(covered.data, 256, 0);
        for (int cell = 0; cell < 256; ++cell) {
            if (layout[0][cell]) digits[0][cell] = 9;
            else mss::forEachAdjacent(cell / 16, cell % 16, 16, 16, [&](int y, int x) { digits[0][cell] += layout[y][x]; });
        }
        int bv = 0;
        mss::vector<int> &queue = workspace.queue;
        for (int cell = 0; cell < 256; ++cell) {
            if (digits[0][cell] || seen[cell]) continue;
            ++bv; queue.resize(0); queue.push_back(cell); seen[cell] = 1;
            for (int at = 0; at < (int)queue.size; ++at) {
                const int zero = queue[at]; covered[zero] = 1;
                mss::forEachAdjacent(zero / 16, zero % 16, 16, 16, [&](int y, int x) {
                    const int near = y * 16 + x; covered[near] = 1;
                    if (!digits[0][near] && !seen[near]) { seen[near] = 1; queue.push_back(near); }
                });
            }
        }
        for (int cell = 0; cell < 256; ++cell) bv += !layout[0][cell] && !covered[cell];
        return bv;
    }
    bool accepted(const mss::Grid<char> &layout, int bv) {
        // 严格大于 160%，DOM 必须小于 5*3BV/8；全盘未揭且无实旗。
        return mss::ThrPDom().minimum(layout, (5 * bv - 1) / 8).found();
    }
    int number(const Episode &episode, int cell) {
        if (episode.mines.test(cell)) return 9;
        int digit = 0;
        mss::forEachAdjacent(cell / 16, cell % 16, 16, 16, [&](int y, int x) { digit += episode.mines.test(y * 16 + x); });
        return digit;
    }
    mss::thrp::Move suggest(Episode &episode, mss::vector<mss::probability::ObservedBoard::CellId> &recommendations, const Config &config) {
        const mss::Position::ProbabilityResult probability = mss::Position().analyzeProbability(episode.position, episode.positions);
        const mss::thrp::Move safe = mss::JavaSafeEff().analyze(episode.position, episode.positions, probability, episode.flags);
        if (safe.kind != mss::thrp::Move::Kind::None) return safe;
        mss::WinRate().recommend(episode.position, episode.positions, config.policy, recommendations);
        return {mss::thrp::Move::Kind::Open, recommendations[0]};
    }
    // 双击可能同时翻完安全格和踩雷，整次开格无雷才更新盘面。
    void reveal(Episode &episode, const mss::thrp::Move &move) {
        Workspace &workspace = getWorkspace();
        mss::vector<int> &queue = workspace.queue;
        mss::vector<char> &seen = workspace.seen;
        queue.resize(0); seen.resize(256); std::fill_n(seen.data, 256, 0);
        auto add = [&](int cell) {
            if (seen[cell] || episode.flags.test(cell) || mss::probability::ObservedBoard().isNumber(episode.position.board.cells[0][cell])) return;
            seen[cell] = 1; queue.push_back(cell);
        };
        if (move.kind == mss::thrp::Move::Kind::Open) add(move.cell);
        else mss::forEachAdjacent(move.cell / 16, move.cell % 16, 16, 16, [&](int y, int x) { add(y * 16 + x); });
        for (int at = 0; at < (int)queue.size; ++at) {
            const int cell = queue[at];
            const int digit = number(episode, cell);
            if (digit == 9) { episode.state = Episode::State::Lost; return; }
            if (digit == 0)
                mss::forEachAdjacent(cell / 16, cell % 16, 16, 16, [&](int y, int x) { add(y * 16 + x); });
        }
        mss::vector<mss::probability::ObservedBoard::Delta::Change> &changes = workspace.changes;
        changes.resize(0);
        for (int at = 0; at < (int)queue.size; ++at) {
            const int cell = queue[at];
            changes.push_back({cell, episode.position.board.cells[0][cell], (Cell)number(episode, cell)});
            --episode.remainingSafe;
        }
        if (episode.remainingSafe == 0) episode.state = Episode::State::Won;
        mss::Position().update(episode.position, changes, episode.positions);
    }
    void apply(Episode &episode, const mss::thrp::Move &move) {
        if (move.kind == mss::thrp::Move::Kind::Chord) {
            int index = 0;
            mss::forEachAdjacent(move.cell / 16, move.cell % 16, 16, 16, [&](int y, int x) {
                if (move.addFlags & (1 << index)) { episode.flags.set(y * 16 + x); ++episode.paid; }
                ++index;
            });
        }
        ++episode.paid;
        reveal(episode, move);
    }
    long double score(unsigned char code, int bv) {
        return code == 0 || code == 255 ? 0 : std::exp2(20.0L * (bv - code) / code);
    }
    unsigned char rollout(const World &world, const mss::probability::ObservedBoard::Result &view, const mss::DynamicBitset &flags,
                          int paid, const mss::thrp::Move &move, mss::vector<mss::probability::ObservedBoard::CellId> &recommendations, const Config &config) {
        Episode branch(world.mines, view, flags, paid, config);
        apply(branch, move);
        while (branch.state == Episode::State::Running) apply(branch, suggest(branch, recommendations, config));
        if (branch.state == Episode::State::Lost) return 0;
        return branch.paid > world.bv ? 255 : branch.paid;
    }
    bool eligible(const mss::probability::ObservedBoard::Result &view, int cell) {
        if (cell == 0 || cell == 15 || cell == 240 || cell == 255) return true;
        for (int number = 0; number < 256; ++number)
            if ((int)view.cells[0][number] >= 1 && (int)view.cells[0][number] <= 8 &&
                std::abs(number / 16 - cell / 16) + std::abs(number % 16 - cell % 16) <= 3) return true;
        return false;
    }
    void candidates(const mss::probability::ObservedBoard::Result &view, const mss::DynamicBitset &flags, mss::vector<Arm> &arms) {
        arms.resize(0);
        for (int cell = 0; cell < 256; ++cell) {
            if (flags.test(cell)) continue;
            if (!mss::probability::ObservedBoard().isNumber(view.cells[0][cell])) {
                if (eligible(view, cell)) arms.push_back(Arm(mss::thrp::Move(mss::thrp::Move::Kind::Open, cell)));
                continue;
            }
            const int digit = (int)view.cells[0][cell];
            if (digit < 1 || digit > 8) continue;
            unsigned int available = 0; int index = 0, missing = digit;
            mss::forEachAdjacent(cell / 16, cell % 16, 16, 16, [&](int y, int x) {
                if (flags.test(y * 16 + x)) --missing;
                else if (!mss::probability::ObservedBoard().isNumber(view.cells[y][x])) available |= 1 << index;
                ++index;
            });
            if (missing < 0 || missing >= std::popcount(available)) continue;
            for (unsigned int subset = 0; subset < 256; ++subset)
                if ((subset & ~available) == 0 && std::popcount(subset) == missing)
                    arms.push_back(Arm(mss::thrp::Move(mss::thrp::Move::Kind::Chord, cell, subset)));
        }
    }

    void appendWorld(Result &result, const mss::Grid<char> &layout, bool high) {
        const int bv = threeBV(layout);
        if (!high || accepted(layout, bv)) result.worlds.push_back({mask(layout), bv});
    }
    void enumerate(mss::Position::State &position, mss::Position::Pool &positions, Result &result, const Config &config) {
        // countWays 已同步求解结构；每个 Shape 只取一次完整 Box 雷数解，再展开格内组合。
        Workspace &workspace = getWorkspace();
        mss::vector<mss::probability::ShapeSolver::Assignments> &solutions = workspace.enumeration.assignments;
        mss::vector<int> &freeCells = workspace.enumeration.freeCells;
        mss::vector<int> &suffixMin = workspace.enumeration.suffixMin, &suffixMax = workspace.enumeration.suffixMax;
        mss::Grid<char> &layout = workspace.layout;
        mss::probability::ShapeSolver::AssignmentPool assignments(positions.structure);
        const mss::probability::Structure::Pool::Instances &instances = positions.structure.instances;
        const int count = (int)position.structure.instanceIds.size;
        solutions.resize(count); freeCells.resize(0); layout.resize(16, 16, 0);
        position.basic.tCells([&](int cell) { freeCells.push_back(cell); });
        for (int cell = 0; cell < 256; ++cell) layout[0][cell] = position.basic.marks[0][cell] == mss::probability::Basic::Mark::F;
        suffixMin.resize(count + 1); suffixMax.resize(count + 1);
        suffixMin[count] = 0; suffixMax[count] = (int)freeCells.size;
        for (int i = count - 1; i >= 0; --i) {
            const mss::probability::Structure::Instance &instance = instances.list[position.structure.instanceIds[i]];
            solutions[i] = mss::probability::ShapeSolver().assignments(instance, assignments);
            int minimum = 256, maximum = 0;
            for (const mss::probability::ShapeSolver::Assignment &entry : assignments.storage.entries.span(solutions[i].entries)) {
                minimum = (std::min)(minimum, entry.mineCount); maximum = (std::max)(maximum, entry.mineCount);
            }
            suffixMin[i] = suffixMin[i + 1] + minimum; suffixMax[i] = suffixMax[i + 1] + maximum;
        }
        auto enumerateFree = [&]<typename Self>(Self &self, int start, int remaining) -> void {
            if (remaining == 0) { appendWorld(result, layout, config.highPotential); return; }
            for (int i = start; i <= (int)freeCells.size - remaining; ++i) {
                layout[0][freeCells[i]] = 1;
                self(self, i + 1, remaining - 1);
                layout[0][freeCells[i]] = 0;
            }
        };
        auto enumerateInstances = [&]<typename Self>(Self &self, int index, int remaining) -> void {
            if (index == count) { enumerateFree(enumerateFree, 0, remaining); return; }
            const mss::probability::Structure::Instance &instance = instances.list[position.structure.instanceIds[index]];
            const mss::probability::ShapeSolver::Assignments &solution = solutions[index];
            for (const mss::probability::ShapeSolver::Assignment &entry : assignments.storage.entries.span(solution.entries)) {
                const int left = remaining - entry.mineCount;
                if (left < suffixMin[index + 1] || left > suffixMax[index + 1]) continue;
                auto enumerateBoxes = [&]<typename BoxSelf>(BoxSelf &boxSelf, int box) -> void {
                    if (box == solution.boxCount) { self(self, index + 1, left); return; }
                    const mss::vectorPool<int>::vector cells = instances.boxes.span(instance.boxes)[box];
                    const int mines = assignments.storage.boxMines.data[solution.boxMines.offset + entry.boxMinesOffset + box];
                    auto enumerateCells = [&]<typename CellSelf>(CellSelf &cellSelf, int start, int needed) -> void {
                        if (needed == 0) { boxSelf(boxSelf, box + 1); return; }
                        for (int i = start; i <= (int)cells.count - needed; ++i) {
                            const int cell = instances.cells.data[cells.offset + i]; layout[0][cell] = 1;
                            cellSelf(cellSelf, i + 1, needed - 1);
                            layout[0][cell] = 0;
                        }
                    };
                    enumerateCells(enumerateCells, 0, mines);
                };
                enumerateBoxes(enumerateBoxes, 0);
            }
        };
        enumerateInstances(enumerateInstances, 0, position.board.totalMines - position.basic.mineSum);
        // 固定为按格号依次取安全/雷的顺序，使已有 IOEMC004 的 shuffle seed 仍可还原同一图序。
        std::sort(result.worlds.data, result.worlds.data + result.worlds.size, [](const World &a, const World &b) {
            for (int word = 0; word < 4; ++word) {
                const std::uint64_t difference = a.mines.word(word) ^ b.mines.word(word);
                if (difference) return (a.mines.word(word) & (UINT64_C(1) << std::countr_zero(difference))) == 0;
            }
            return false;
        });
    }
    int uniform(mss::Random &random, int count) {
        const std::uint64_t limit = UINT64_MAX - UINT64_MAX % count;
        std::uint64_t bits;
        do { bits = random.next(); } while (bits >= limit);
        return bits % count;
    }
    void shuffle(Result &result) {
        mss::Random random(result.drawSeed.lo, result.drawSeed.hi);
        for (int i = (int)result.worlds.size - 1; i > 0; --i) std::swap(result.worlds[i], result.worlds[uniform(random, i + 1)]);
    }
    bool ensure(int at, Result &result, mss::Position::State &position,
                mss::probability::ShapeSolver::AssignmentPool &assignments, mss::Random &random, const Config &config,
                std::uint64_t gameId, int threadId, int paid) {
        if (result.enumerated) return at < (int)result.worlds.size;
        Workspace &workspace = getWorkspace();
        std::uint64_t draws = 0, rejected = 0;
        while (at >= (int)result.worlds.size) {
            const mss::U128 seed{random.next(), random.next()};
            mss::probability::Probability().sampleMineBoard(position.board, position.basic, position.structure, assignments, seed, workspace.layout);
            const std::size_t before = result.worlds.size;
            appendWorld(result, workspace.layout, config.highPotential);
            ++draws;
            if (config.highPotential && result.worlds.size != before) result.seeds.push_back(seed);
            if (result.worlds.size == before && ++rejected % 100000 == 0) {
                std::fprintf(stderr, "threadId=%d gameId=%llu paid=%d draws=%llu rejected=%llu\n", threadId,
                    (unsigned long long)gameId, paid, (unsigned long long)draws, (unsigned long long)rejected);
                std::fflush(stderr);
            }
        }
        return true;
    }
    unsigned char record(const Arm &arm, int at, const mss::vectorPool<unsigned char> &pool) {
        return pool.data[arm.records.offset + at];
    }
    // 危险：池里保留旧容量块，只有 records.count 个字节已写入；扩容后按下标复制，再写新字节。
    void append(Arm &arm, mss::vectorPool<unsigned char> &pool, unsigned char code) {
        if (arm.records.count == arm.capacity) {
            const std::size_t offset = pool.data.size, capacity = arm.capacity ? arm.capacity * 2 : 4;
            pool.data.resize(offset + capacity);
            for (std::size_t i = 0; i < arm.records.count; ++i) pool.data[offset + i] = pool.data[arm.records.offset + i];
            arm.records.offset = offset; arm.capacity = capacity;
        }
        pool.data[arm.records.offset + arm.records.count++] = code;
    }
    Pair pair(int a, int b, Result &result) {
        const std::uint64_t key = (std::uint64_t)b * result.arms.size + a;
        Pair *value = result.pairs.find(key);
        if (!value) { result.pairs.emplace(key, {0, 0, 0}); value = result.pairs.find(key); }
        const int n = (int)(std::min)(result.arms[a].records.count, result.arms[b].records.count);
        while (value->n < n) {
            const int at = value->n, bv = result.worlds[at].bv;
            const long double difference = score(record(result.arms[a], at, result.records), bv) - score(record(result.arms[b], at, result.records), bv);
            const long double delta = difference - value->mean;
            value->mean += delta / ++value->n;
            value->m2 += delta * (difference - value->mean);
        }
        return *value;
    }
    int best(Result &result) {
        int chosen = -1; // 尚无任何已测招法。
        std::size_t longest = 0;
        for (int arm = 0; arm < (int)result.arms.size; ++arm) longest = (std::max)(longest, result.arms[arm].records.count);
        for (int arm = 0; arm < (int)result.arms.size; ++arm) if (longest && result.arms[arm].records.count == longest) {
            // 同一完整前缀、相同分母，比较总分等价于比较均分，平分保留较小下标。
            if (chosen < 0 || result.arms[arm].sum > result.arms[chosen].sum) chosen = arm;
        }
        return chosen;
    }
    bool take(int arm, int at, Result &result, Episode &actual, mss::vector<mss::probability::ObservedBoard::CellId> &recommendations, const Config &config) {
        if (result.calls == config.rollouts) return false;
        ++result.calls;
        Arm &target = result.arms[arm];
        const unsigned char code = rollout(result.worlds[at], actual.position.board, actual.flags, actual.paid, target.move, recommendations, config);
        append(target, result.records, code);
        target.wins += code != 0; target.losses += code == 0; target.sum += score(code, result.worlds[at].bv);
        return true;
    }
    void integer(std::FILE *file, std::uint64_t value, int bytes) {
        for (int i = 0; i < bytes; ++i) mss::assert_(std::fputc((value >> (8 * i)) & 255, file) != EOF, "采集文件写入失败");
    }
    void seed(std::FILE *file, mss::U128 value) { integer(file, value.lo, 8); integer(file, value.hi, 8); }
    // IOEMC004：high/enumerated 各 u8，预算/paid 各 u32，实盘 U128 RNG seed，公开格 256 字节，图数/招数各 u32。
    // 小总体只存 U128 shuffle seed；普通 MC 存初始流 seed；高潜力 MC 存每张通过筛选的 U128 sampleMineBoard seed。
    // 随后每图一字节 3BV。每招为格号 u16、chord u8、补旗掩码 u8、胜数/负数 u32、均分 f64、胜负数之和个结果字节。
    // 0=负，1～216=正分胜局总击数，255=零分胜局。零条记录的均分为 NaN，表示未知。
    // 公开格 0～8=数字，9=未开，10=实旗；还原概率局面时实旗还原成 Hidden。补旗掩码按盘内八邻格顺序。
    void save(const Config &config, std::uint64_t gameId, int threadId, mss::U128 gameSeed, Episode &actual, const Result &result) {
        std::size_t maps = 0;
        for (const Arm *arm = result.arms.data; arm != result.arms.data + result.arms.size; ++arm) maps = (std::max)(maps, arm->records.count);
        char path[4096], temporary[sizeof(path) + sizeof(".part") - 1];
        const std::uint64_t time = timestamp();
        std::snprintf(path, sizeof(path), "%s/%s-%llu-t%d-%llu-%d.ioe", config.directory, config.highPotential ? "high" : "ordinary",
            (unsigned long long)time, threadId, (unsigned long long)gameId, actual.paid);
        std::snprintf(temporary, sizeof(temporary), "%s.part", path);
        std::FILE *file = std::fopen(temporary, "wbx");
        mss::assert_(file, "无法创建采集文件");
        std::error_code error;
        std::fwrite("IOEMC004", 1, 8, file);
        integer(file, config.highPotential, 1); integer(file, result.enumerated, 1); integer(file, config.rollouts, 4); integer(file, actual.paid, 4);
        seed(file, gameSeed);
        for (int cell = 0; cell < 256; ++cell) integer(file, actual.flags.test(cell) ? 10 :
            mss::probability::ObservedBoard().isNumber(actual.position.board.cells[0][cell]) ? (int)actual.position.board.cells[0][cell] : 9, 1);
        integer(file, maps, 4); integer(file, result.arms.size, 4);
        if (result.enumerated || !config.highPotential) seed(file, result.drawSeed);
        else for (int i = 0; i < (int)maps; ++i) seed(file, result.seeds[i]);
        for (int i = 0; i < (int)maps; ++i) integer(file, result.worlds[i].bv, 1);
        for (int arm = 0; arm < (int)result.arms.size; ++arm) {
            const Arm &row = result.arms[arm];
            integer(file, row.move.cell, 2); integer(file, row.move.kind == mss::thrp::Move::Kind::Chord, 1); integer(file, row.move.addFlags, 1);
            integer(file, row.wins, 4); integer(file, row.losses, 4);
            const double mean = row.records.count ? row.sum / row.records.count : std::numeric_limits<double>::quiet_NaN();
            integer(file, std::bit_cast<std::uint64_t>(mean), 8);
            mss::assert_(std::fwrite(result.records.data.data + row.records.offset, 1, row.records.count, file) == row.records.count, "续打记录写入失败");
        }
        mss::assert_(std::fclose(file) == 0, "关闭采集文件失败");
        std::filesystem::rename(temporary, path, error); mss::assert_(!error, "发布采集文件失败");
        std::printf("%s：%zu 张图，%zu 招，%d 条记录\n", path, maps, result.arms.size, result.calls);
        std::fflush(stdout);
    }
    mss::thrp::Move collect(Episode &actual, mss::U128 gameSeed, std::uint64_t id, int threadId, mss::vector<mss::probability::ObservedBoard::CellId> &recommendations, const Config &config) {
        mss::Position::Pool positions;
        mss::Position::State position = mss::Position().analyze(actual.position.board, positions, config.position);
        const long double total = mss::Position().countWays(position, positions);
        const mss::U128 drawSeed{mss::splitmix64(id), mss::splitmix64(actual.paid)};
        Result result(drawSeed, total < config.enumerationLimit);
        mss::probability::ShapeSolver::AssignmentPool assignments(positions.structure);
        mss::Random random(drawSeed.lo, drawSeed.hi);
        auto ensureWorld = [&](int at) { return ensure(at, result, position, assignments, random, config, id, threadId, actual.paid); };
        if (result.enumerated) { enumerate(position, positions, result, config); shuffle(result); }
        else ensureWorld(0);
        mss::assert_(result.worlds.size != 0, "当前局面没有相容的合格雷图");
        candidates(position.board, actual.flags, result.arms);
        mss::assert_(result.arms.size != 0, "当前局面没有可用招法");
        for (int at = 0; at < 4 && result.calls < config.rollouts; ++at) {
            if (!ensureWorld(at)) break;
            for (int arm = 0; arm < (int)result.arms.size && result.calls < config.rollouts; ++arm) take(arm, at, result, actual, recommendations, config);
        }
        Workspace &workspace = getWorkspace();
        mss::vector<long double> &variances = workspace.variances;
        variances.resize(0);
        const int initial = best(result);
        for (int arm = 0; arm < (int)result.arms.size; ++arm) if (arm != initial) {
            const Pair p = pair(arm, initial, result);
            if (p.n > 1 && p.m2 > 0) variances.push_back(p.m2 / (p.n - 1));
        }
        if (variances.size) std::sort(variances.data, variances.data + variances.size);
        const long double prior = variances.size ? (std::max)(1.0L, variances[variances.size / 2]) : 1;
        while (result.calls < config.rollouts) {
            const int leader = best(result);
            int selected = -1, at = 0; long double priority = -1;
            for (int arm = 0; arm < (int)result.arms.size; ++arm) if (arm != leader) {
                const Pair p = pair(arm, leader, result); const int n = p.n;
                if (result.enumerated && n >= (int)result.worlds.size) continue;
                const int pending = (result.arms[arm].records.count == (std::size_t)n) + (result.arms[leader].records.count == (std::size_t)n);
                const long double v = (p.m2 + 4 * prior) / (n + 3);
                const long double value = 0.5L * std::erfc(-p.mean / std::sqrt(2 * v / n)) * v / (n * (n + 1.0L) * pending);
                if (value > priority) { priority = value; selected = arm; at = n; }
            }
            if (selected < 0 || !ensureWorld(at)) break;
            const int pending[2] = {leader, selected};
            for (int i = 0; i < 2; ++i) if (result.arms[pending[i]].records.count == (std::size_t)at)
                take(pending[i], at, result, actual, recommendations, config);
        }
        const mss::thrp::Move chosen = result.arms[best(result)].move;
        save(config, id, threadId, gameSeed, actual, result);
        return chosen;
    }
    void game(std::uint64_t id, int threadId, mss::vector<mss::probability::ObservedBoard::CellId> &recommendations, const Config &config, const std::atomic<bool> *stop) {
        mss::Random random(mss::splitmix64(id), mss::splitmix64(config.seed));
        mss::U128 actualSeed{random.next(), random.next()};
        Workspace &workspace = getWorkspace();
        mss::Grid<char> &layout = workspace.layout;
        for (;;) {
            if (stop && stop->load(std::memory_order_relaxed)) return;
            actualSeed = mss::Minefield().safeSeed(256, 40, actualSeed, 0);
            mss::Random generation(actualSeed.lo, actualSeed.hi);
            layout.resize(16, 16, 0); mss::Minefield().generate(layout, 40, generation);
            if (!config.highPotential || accepted(layout, threeBV(layout))) break;
            actualSeed = {random.next(), random.next()};
        }
        Episode episode(mask(layout), config);
        for (int corner : {0, 15, 240, 255}) {
            if (episode.state != Episode::State::Running) break;
            if (mss::probability::ObservedBoard().isNumber(episode.position.board.cells[0][corner])) continue;
            const mss::Position::ProbabilityResult probability = mss::Position().analyzeProbability(episode.position, episode.positions);
            if (mss::probability::Probability().mineProbability(probability.boxes, episode.positions.probabilities, corner,
                episode.position.board, episode.position.basic, episode.position.structure) == 1.0L) continue;
            apply(episode, mss::thrp::Move(mss::thrp::Move::Kind::Open, corner));
        }
        while (episode.state == Episode::State::Running && (!stop || !stop->load(std::memory_order_relaxed))) {
            const mss::thrp::Move move = uniform(random, 10) == 0 ? collect(episode, actualSeed, id, threadId, recommendations, config) :
                suggest(episode, recommendations, config);
            apply(episode, move);
        }
    }
    // 每个工作线程复用推荐格缓冲，采集完当前样本后才检查停机。
    void work(int threadId, std::atomic<std::uint64_t> &next, const Config &config, const std::atomic<bool> *stop) {
        mss::vector<mss::probability::ObservedBoard::CellId> recommendations;
        while (!stop || !stop->load(std::memory_order_relaxed)) game(next.fetch_add(1), threadId, recommendations, config, stop);
    }
    std::uint64_t timestamp() {
        return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    }
    void run() { run("ioe-40000", 1, true, nullptr); }
    void run(const char *directory, int workers, bool highPotential, const std::atomic<bool> *stop) {
        Config config{directory, workers, highPotential, timestamp(), 40000, 40000, {{mss::probability::ShapeSolver::Config::Order::Auto}}, {}};
        config.policy.anytime = mss::winrate::AnytimeSearch::Config{6, 3, 1, 2, mss::winrate::AnytimeSearch::Config::Risk{2, 1}, 1024LL};
        run(config, stop);
    }
    // stop 若非空，调用方须保留至 run 返回。已开始的样本按原预算采完并发布。
    void run(const Config &config, const std::atomic<bool> *stop = nullptr) {
        mss::assert_(config.workers > 0 && config.rollouts > 0 && config.enumerationLimit > 0 && !config.policy.exact.hasValue(), "采集配置无效：续打必须关闭胜率暴力残局");
        std::error_code error; std::filesystem::create_directories(config.directory, error);
        mss::assert_(!error, "无法创建采集目录");
        std::atomic<std::uint64_t> next(config.seed);
        std::thread *threads = new std::thread[config.workers - 1];
        auto worker = [&](int threadId) {
            if (threadId != 0) mss::FloatingPoint().initializeThread();
            work(threadId, next, config, stop);
        };
        for (int i = 0; i < config.workers - 1; ++i) threads[i] = std::thread(worker, i + 1);
        worker(0);
        for (int i = 0; i < config.workers - 1; ++i) threads[i].join();
        delete[] threads;
    }
};

} // 命名空间 test::benchmark
