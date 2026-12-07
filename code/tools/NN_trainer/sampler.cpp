#include "sampler.h"

#include "game_play.h"
#include "algo/thrp_engine/dom/dom.h"
#include "algo/thrp_engine/effboard_finder/eff_opening.h"
#include "core/assert.h"
#include "core/compiler.h"
#include "core/datastructure/flat_hashtable.h"
#include "core/datastructure/vector_pool.h"

#include <zlib.h>

#include <algorithm>
#include <bit>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <thread>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

namespace mss::nn_trainer {

struct Sampler::Workspace {
    Grid<char> layout;
    vector<probability::ShapeSolver::Assignments> solutions;
    vector<int> freeCells, suffixMin, suffixMax;
    vector<long double> variances;
    InferReservoir::Input input;

    Workspace() : layout(16, 16, 0) {}
};

struct Sampler::Run {
    using Clock = std::chrono::steady_clock;

    struct CompatibleWorlds {
        using Bits = bitMask<4>;
        struct World { Bits mines; int bv; };

        // 大根在不同工作线程间移交；局面和它引用的两个池随根生存。
        struct Analysis {
            Position::Pool positions;
            Position::State position;
            probability::ShapeSolver::AssignmentPool assignments;
            U128 stream;

            Analysis(const probability::ObservedBoard::Result &board, U128 seed, int paid)
                : position(Position().analyze(board, positions, {{probability::ShapeSolver::Config::Order::Auto}})),
                  assignments(positions.structure), stream(seed.lo ^ splitmix64(paid), seed.hi) {}
        };

        vector<World> worlds;
        vector<Bits> pending;
        std::unique_ptr<Analysis> analysis;

        bool enumerated() const { return !analysis; }
        bool exhausted() const { return enumerated() && !pending.size; }

        void prepare(const probability::ObservedBoard::Result &board, U128 seed, int paid) {
            analysis = std::make_unique<Analysis>(board, seed, paid);
            const long double ways = Position().countWays(analysis->position, analysis->positions);
            assert_(ways > 0, "采样根不存在相容雷图");
            if (ways >= 8192) return;
            Workspace &workspace = Sampler().getWorkspace();
            enumerate(analysis->position, analysis->positions, analysis->assignments, workspace.layout, workspace.solutions,
                      workspace.freeCells, workspace.suffixMin, workspace.suffixMax);
            analysis.reset();
            assert_(pending.size > 0 && pending.size < 8192, "相容雷图枚举数量无效");
            std::sort(pending.data, pending.data + pending.size, [](const Bits &a, const Bits &b) {
                for (int word = 0; word < 4; ++word) {
                    const unsigned long long difference = a.word(word) ^ b.word(word);
                    if (difference) return (a.word(word) & (1ULL << std::countr_zero(difference))) == 0;
                }
                return false;
            });
            Random random(splitmix64(seed.lo ^ paid), splitmix64(seed.hi ^ splitmix64(paid)));
            for (int i = (int)pending.size - 1; i > 0; --i) std::swap(pending[i], pending[uniform(random, i + 1)]);
        }

        int uniform(Random &random, int count) {
            constexpr unsigned long long largest = std::numeric_limits<unsigned long long>::max();
            const unsigned long long limit = largest - largest % count;
            unsigned long long value;
            do value = random.next(); while (value >= limit);
            return value % count;
        }

        void ensure(int count) {
            if ((int)worlds.size >= count || exhausted()) return;
            Grid<char> &layout = Sampler().getWorkspace().layout;
            if (analysis) {
                const Position::State &position = analysis->position;
                while ((int)worlds.size < count) {
                    const unsigned long long world = worlds.size;
                    Random random(splitmix64(analysis->stream.lo ^ world),
                                  splitmix64(analysis->stream.hi ^ splitmix64(world ^ 0xd2777e21ea0332ddULL)));
                    int bv;
                    do {
                        probability::Probability().sampleMineBoard(position.board, position.basic, position.structure,
                                                                   analysis->assignments, {random.next(), random.next()}, layout);
                        bv = highPotentialBv(layout);
                    } while (!bv);
                    Bits mines;
                    for (int cell = 0; cell < 256; ++cell) if (layout[0][cell]) mines.set(cell);
                    worlds.push_back({mines, bv});
                }
                return;
            }
            while ((int)worlds.size < count && pending.size) {
                const Bits mines = pending[--pending.size];
                layout.fill(0);
                mines.forEachSetBit([&](int cell) { layout[0][cell] = 1; });
                const int bv = highPotentialBv(layout);
                if (bv) worlds.push_back({mines, bv});
            }
            if (!pending.size) pending.release();
        }

      private:
        int highPotentialBv(const Grid<char> &layout) {
            const EffOpening::Estimate estimate = EffOpening().estimate(layout, 160);
            const int budget = (100 * estimate.threeBV - 1) / 160;
            return estimate.clicks <= budget || ThrPDom().minimum(layout, budget).found() ? estimate.threeBV : 0;
        }

        void enumerate(const Position::State &position, const Position::Pool &positions, probability::ShapeSolver::AssignmentPool &assignments,
                       Grid<char> &layout, vector<probability::ShapeSolver::Assignments> &solutions,
                       vector<int> &freeCells, vector<int> &suffixMin, vector<int> &suffixMax) {
            using ShapeSolver = probability::ShapeSolver;
            using Structure = probability::Structure;
            const Structure::Pool::Instances &instances = positions.structure.instances;
            const int count = position.structure.instanceIds.size;
            solutions.resize(count);
            freeCells.resize(0);
            suffixMin.resize(count + 1);
            suffixMax.resize(count + 1);
            position.basic.tCells([&](int cell) { freeCells.push_back(cell); });
            for (int i = 0; i < 256; ++i) layout[0][i] = position.basic.marks[0][i] == probability::Basic::Mark::F;
            suffixMin[count] = 0;
            suffixMax[count] = freeCells.size;
            for (int i = count - 1; i >= 0; --i) {
                const Structure::Instance &instance = instances.list[position.structure.instanceIds[i]];
                solutions[i] = ShapeSolver().assignments(instance, assignments);
                int least = 256, most = 0;
                for (const ShapeSolver::Assignment &entry : assignments.storage.entries.span(solutions[i].entries)) {
                    least = std::min(least, entry.mineCount);
                    most = std::max(most, entry.mineCount);
                }
                suffixMin[i] = suffixMin[i + 1] + least;
                suffixMax[i] = suffixMax[i + 1] + most;
            }
            const auto free = [&]<typename Self>(const Self &self, int first, int remaining) -> void {
                if (!remaining) {
                    Bits mines;
                    for (int cell = 0; cell < 256; ++cell) if (layout[0][cell]) mines.set(cell);
                    pending.push_back(mines);
                    return;
                }
                for (int i = first; i <= (int)freeCells.size - remaining; ++i) {
                    layout[0][freeCells[i]] = 1;
                    self(self, i + 1, remaining - 1);
                    layout[0][freeCells[i]] = 0;
                }
            };
            const auto blocks = [&]<typename Self>(const Self &self, int index, int remaining) -> void {
                if (index == count) {
                    free(free, 0, remaining);
                    return;
                }
                const Structure::Instance &instance = instances.list[position.structure.instanceIds[index]];
                const ShapeSolver::Assignments &solution = solutions[index];
                for (const ShapeSolver::Assignment &entry : assignments.storage.entries.span(solution.entries)) {
                    const int left = remaining - entry.mineCount;
                    if (left < suffixMin[index + 1] || left > suffixMax[index + 1]) continue;
                    const auto boxes = [&]<typename BoxSelf>(const BoxSelf &recur, int box) -> void {
                        if (box == solution.boxCount) {
                            self(self, index + 1, left);
                            return;
                        }
                        const vectorPool<int>::vector cells = instances.boxes.span(instance.boxes)[box];
                        const int mines = assignments.storage.boxMines.data[solution.boxMines.offset + entry.boxMinesOffset + box];
                        const auto choices = [&]<typename CellSelf>(const CellSelf &select, int first, int needed) -> void {
                            if (!needed) {
                                recur(recur, box + 1);
                                return;
                            }
                            for (int i = first; i <= (int)cells.count - needed; ++i) {
                                const int cell = instances.cells.data[cells.offset + i];
                                layout[0][cell] = 1;
                                select(select, i + 1, needed - 1);
                                layout[0][cell] = 0;
                            }
                        };
                        choices(choices, 0, mines);
                    };
                    boxes(boxes, 0);
                }
            };
            blocks(blocks, 0, position.board.totalMines - position.basic.mineSum);
        }
    };

    struct RolloutSearch {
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
        RolloutSearch(const CompatibleWorlds &worlds)
            : worlds(worlds), budget(40000), prior(1), outstanding(0), priorReady(false) {}

        const vector<Job> &jobs() const { return round; }

        // 第一轮可并行预热，之后每轮最多两条续打。确认雷图耗尽后可重新规划尚未派出的轮次。
        // 空列表表示搜索结束。
        const vector<Job> &plan() {
            round.resize(0);
            if (result.calls == budget) return round;
            const int arms = result.arms.size;
            const int available = worlds.exhausted() ? (int)worlds.worlds.size : std::numeric_limits<int>::max();
            if (result.calls == 0) {
                const int warm = std::min(4, available);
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
                    if (n >= available) continue;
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
            return round;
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

        const CompatibleWorlds &worlds;
        const int budget;
        FlatHashTable<unsigned long long, Pair, SplitMix64Hash> pairs;
        vector<Job> round;
        // 危险：仅写回已完成的槽。整轮全部回收后才读取，容量跨轮复用。
        vector<unsigned char> outcomes;
        long double prior;
        int outstanding;
        bool priorReady;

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
            vector<long double> &variances = Sampler().getWorkspace().variances;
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

    struct SampleRecord {
        struct Candidate {
            thrp::Move move;
            unsigned char reveal, alive;
        };

        U128 seed;
        unsigned long long ordinal;
        int paid, bv;
        unsigned char view[256];
        vector<Candidate> candidates;
        vector<unsigned char> features;
        vector<unsigned char> worldBv;
        bool enumerated;
        RolloutSearch::Result result;
        thrp::Move chosen;
        SampleRecord *next;

        SampleRecord(const GamePlay::Match &match, const GamePlay::Opening &opening, unsigned long long ordinal,
                     const vector<thrp::Move> &moves, const InferReservoir::Input &input)
            : seed(opening.gameSeed), ordinal(ordinal), paid(match.paid()), bv(opening.bv), next(nullptr) {
            using State = probability::ObservedBoard::CellState;
            const probability::ObservedBoard::Result &board = match.board();
            const DynamicBitset &flags = match.flags();
            for (int i = 0; i < 256; ++i) {
                const State value = board.cells[0][i];
                if (value == State::ForcedMine) view[i] = flags.test(i) ? 13 : 11;
                else if (value == State::ForcedSafe) view[i] = flags.test(i) ? 14 : 12;
                else view[i] = flags.test(i) ? 10 : (unsigned char)value;
            }
            candidates.resize(moves.size);
            features.resize(sizeof input.planes + moves.size * 9 * sizeof(float));
            std::memcpy(features.data, input.planes, sizeof input.planes);
            for (int i = 0; i < (int)moves.size; ++i) {
                const InferReservoir::Input::Features &feature = input.features[i];
                candidates[i] = {moves[i], feature.revealMask, input.alive[i]};
                std::memcpy(features.data + sizeof input.planes + i * sizeof feature.scalars, feature.scalars, sizeof feature.scalars);
            }
        }

        void complete(const CompatibleWorlds &worlds, RolloutSearch::Result &completed, const thrp::Move &best) {
            chosen = best;
            enumerated = worlds.enumerated();
            const int maps = completed.maps();
            worldBv.resize(maps);
            for (int i = 0; i < maps; ++i) worldBv[i] = worlds.worlds[i].bv;
            result.calls = completed.calls;
            result.arms.swap(completed.arms);
            result.records.data.swap(completed.records.data);
        }

        void append(vector<unsigned char> &out, const void *source, std::size_t count) const {
            if (!count) return;
            const std::size_t at = out.size;
            out.resize(at + count);
            std::memcpy(out.data + at, source, count);
        }

        void move(vector<unsigned char> &out, const thrp::Move &move) const {
            const unsigned short cell = move.cell;
            out.push_back((unsigned char)move.kind);
            append(out, &cell, sizeof cell);
            out.push_back(move.addFlags);
            out.push_back(move.removeFlags);
        }

        void encode(vector<unsigned char> &out) const {
            static_assert(std::endian::native == std::endian::little);
            const unsigned long long identity[]{seed.lo, seed.hi, ordinal};
            const unsigned short shape[]{(unsigned short)paid, (unsigned short)bv}, count = candidates.size;
            append(out, identity, sizeof identity);
            append(out, shape, sizeof shape);
            move(out, chosen);
            append(out, &count, sizeof count);
            append(out, view, sizeof view);
            for (int i = 0; i < (int)candidates.size; ++i) {
                const Candidate &candidate = candidates[i];
                move(out, candidate.move);
                out.push_back(candidate.reveal);
                out.push_back(candidate.alive);
            }
            out.push_back(enumerated);
            const unsigned int counts[]{40000, (unsigned int)worldBv.size, (unsigned int)result.calls};
            append(out, counts, sizeof counts);
            append(out, worldBv.data, worldBv.size);
            int at = 0;
            for (int i = 0; i < (int)candidates.size; ++i) {
                const Candidate &candidate = candidates[i];
                const RolloutSearch::Arm *arm = candidate.alive ? &result.arms[at++] : nullptr;
                const unsigned int tally[]{arm ? (unsigned int)arm->wins : 0, arm ? (unsigned int)arm->losses : 0};
                const double mean = arm ? arm->mean() : std::numeric_limits<double>::quiet_NaN();
                append(out, tally, sizeof tally);
                append(out, &mean, sizeof mean);
                if (arm && arm->records.count) append(out, result.records.data.data + arm->records.offset, arm->records.count);
            }
            const unsigned int length = features.size;
            append(out, &length, sizeof length);
            append(out, features.data, length);
        }
    };

    struct ShardOutput {
        enum : int { recordsPerShard = 64 };

        std::filesystem::path directory;
        unsigned long long shards, samples;
        vector<unsigned char> payload, compressed;

        ShardOutput(const std::filesystem::path &directory) : directory(directory), shards(0), samples(0) {
            std::filesystem::create_directories(directory);
            unsigned long long largest = 0;
            for (const std::filesystem::directory_entry &file : std::filesystem::directory_iterator(directory)) {
                if (!file.is_regular_file()) continue;
                const std::string label = file.path().filename().string();
                std::string_view name = label;
                if (!name.starts_with("shard-") || !name.ends_with(".bin")) continue;
                name.remove_prefix(6);
                name.remove_suffix(4);
                unsigned long long index = 0;
                const std::from_chars_result parsed = std::from_chars(name.data(), name.data() + name.size(), index);
                assert_(parsed.ptr == name.data() + name.size() && parsed.ec == std::errc{} && file.path().filename() == filename(index), "正式分片编号无效");
                largest = std::max(largest, index);
                samples += count(file.path());
                ++shards;
            }
            assert_(!shards || largest == shards - 1, "正式分片编号不连续");
        }

        std::string filename(unsigned long long index) const {
            char name[52];
            std::snprintf(name, sizeof name, "shard-%06llu.bin", index);
            return name;
        }

        unsigned int count(const std::filesystem::path &file) const {
            std::ifstream in(file, std::ios::binary);
            char header[16];
            in.read(header, sizeof header);
            assert_(in.gcount() == sizeof header && std::memcmp(header, "THRPNN1", 8) == 0, "已有正式分片头无效");
            z_stream decoder{};
            assert_(inflateInit(&decoder) == Z_OK, "无法初始化分片读取");
            unsigned int records = 0;
            unsigned char compressed[512];
            decoder.next_out = (unsigned char *)&records;
            decoder.avail_out = sizeof records;
            int status = Z_OK;
            while (decoder.avail_out && status == Z_OK) {
                in.read((char *)compressed, sizeof compressed);
                decoder.next_in = compressed;
                decoder.avail_in = in.gcount();
                if (!decoder.avail_in) break;
                status = inflate(&decoder, Z_NO_FLUSH);
            }
            const bool valid = !decoder.avail_out && (status == Z_OK || status == Z_STREAM_END);
            inflateEnd(&decoder);
            assert_(valid && records > 0 && records <= recordsPerShard, "已有正式分片的记录数无效");
            return records;
        }

        void write(const std::unique_ptr<SampleRecord> (&batch)[recordsPerShard], unsigned int count) {
            payload.resize(sizeof count);
            std::memcpy(payload.data, &count, sizeof count);
            for (unsigned int i = 0; i < count; ++i) batch[i]->encode(payload);
            assert_(payload.size <= std::numeric_limits<unsigned int>::max(), "分片解压长度超出格式上限");
            const unsigned int length = payload.size, checksum = crc32(0, payload.data, length);
            uLongf packed = compressBound(length);
            compressed.resize(16 + packed);
            std::memcpy(compressed.data, "THRPNN1", 8);
            std::memcpy(compressed.data + 8, &length, 4);
            std::memcpy(compressed.data + 12, &checksum, 4);
            assert_(compress2(compressed.data + 16, &packed, payload.data, length, Z_DEFAULT_COMPRESSION) == Z_OK, "分片压缩失败");
            const std::filesystem::path file = directory / filename(shards);
            std::filesystem::path staged = file;
            staged += ".part";
            assert_(!std::filesystem::exists(file), "目标正式分片已存在");
    #ifdef _WIN32
            std::FILE *out = _wfopen(staged.c_str(), L"wb");
    #else
            std::FILE *out = std::fopen(staged.c_str(), "wb");
    #endif
            assert_(out != nullptr, "分片输出不可写");
            assert_(std::fwrite(compressed.data, 1, 16 + packed, out) == 16 + packed && std::fflush(out) == 0, "分片写入失败");
    #ifdef _WIN32
            assert_(_commit(_fileno(out)) == 0, "同步分片失败");
    #else
            assert_(fsync(fileno(out)) == 0, "同步分片失败");
    #endif
            assert_(std::fclose(out) == 0, "关闭分片失败");
            std::filesystem::rename(staged, file);
            samples += count;
            ++shards;
            std::printf("shard=%llu samples=%llu\n", shards, samples);
            std::fflush(stdout);
        }
    };

    struct Source {
        GamePlay::Match match;
        GamePlay::Turn turn;
        InferReservoir::Input input;
        GamePlay::Opening opening;
        Random random;
        unsigned long long ordinal;
        bool needsInference; // 拒绝采集时，已有决策可直接送推理。

        Source(unsigned long long ordinal)
            : opening(GamePlay().open(match, GamePlay::OpeningMode::Sample)),
              random(splitmix64(opening.gameSeed.lo), splitmix64(opening.gameSeed.hi)), ordinal(ordinal), needsInference(false) {}

        void reopen(unsigned long long nextOrdinal) {
            opening = GamePlay().open(match, GamePlay::OpeningMode::Sample);
            random = Random(splitmix64(opening.gameSeed.lo), splitmix64(opening.gameSeed.hi));
            ordinal = nextOrdinal;
            needsInference = false;
        }
    };

    struct Queue {
        int head, tail;
        Queue() : head(-1), tail(-1) {}
    };

    struct Root {
        std::unique_ptr<Source> source;
        std::unique_ptr<SampleRecord> sample;
        CompatibleWorlds worlds;
        RolloutSearch search;
        Queue scored;
        std::mutex results;
        // 危险：编号和在途下标在调度器发布该根前写入。
        unsigned long long priority;
        int resident;
        int planned, started;

        Root(std::unique_ptr<Source> &game) : source(game.release()), search(worlds), planned(0), started(0) {}
    };

    struct ReadyRoots {
        struct Newer {
            bool operator()(const Root *left, const Root *right) const { return left->priority > right->priority; }
        };

        vector<Root *> ready;

        ReadyRoots(int capacity) {
            ready.resize(capacity);
            ready.resize(0);
        }

        Root *first() const { return ready.size ? ready[0] : nullptr; }

        void add(Root &root) {
            ready.push_back(&root);
            std::push_heap(ready.data, ready.data + ready.size, Newer());
        }

        Root &take() {
            std::pop_heap(ready.data, ready.data + ready.size, Newer());
            return *ready[--ready.size];
        }
    };

    struct Slot {
        std::unique_ptr<Source> source;
        std::unique_ptr<GamePlay::Match> rollout;
        GamePlay::Turn rolloutTurn;
        Root *root;
        int trial, link;

        Slot() : root(nullptr), trial(0), link(-1) {}
        GamePlay::Match &match() { return root ? *rollout : source->match; }
    };

    struct Task {
        enum class Kind { Stop, Prepare, Score, Rollout, Resume, Main };

        Kind kind;
        int slot;
        Root *root;
        unsigned long long ordinal;
    };

    const Sampler::Config &config;
    ShardOutput &output;
    InferReservoir::Pool pool;
    const int capacity;
    const unsigned long long target;
    std::unique_ptr<Slot[]> slots;
    vector<int> free;
    vector<Root *> roots;
    vector<Source *> resume, availableSources;
    // 各堆只记录当前有对应工作可领的根。读取和改动均持有 schedule。
    ReadyRoots parked, planning, launching, evaluated;
    Queue scored;
    SampleRecord *writes, *tail;
    unsigned long long completed, executed, ordinal, rootId, admitted;
    bool writingDone;
    const Clock::time_point started;
    std::mutex schedule;
    std::condition_variable available, written;

    Run(const SingleNet &net, ShardOutput &out, unsigned long long target, const Sampler::Config &config, int capacity)
        : config(config), output(out), pool(Policy(net), config.inference), capacity(capacity),
          target(target), slots(new Slot[capacity]), parked(capacity), planning(capacity), launching(capacity), evaluated(capacity),
          writes(nullptr), tail(nullptr), completed(out.samples),
          executed(0), ordinal(0), rootId(0), admitted(0), writingDone(false), started(Clock::now()) {
        free.resize(capacity);
        for (int i = 0; i < capacity; ++i) free[i] = capacity - i - 1;
        roots.resize(capacity);
        roots.resize(0);
    }

    ~Run() {
        for (int i = 0; i < (int)roots.size; ++i) delete roots[i];
        for (int i = 0; i < (int)resume.size; ++i) delete resume[i];
        for (int i = 0; i < (int)availableSources.size; ++i) delete availableSources[i];
    }

    void push(Queue &queue, int id) {
        slots[id].link = -1;
        if (queue.tail >= 0) slots[queue.tail].link = id;
        else queue.head = id;
        queue.tail = id;
    }

    int pop(Queue &queue) {
        const int id = queue.head;
        queue.head = slots[id].link;
        if (queue.head < 0) queue.tail = -1;
        return id;
    }

    Task take() {
        using Kind = Task::Kind;
        std::unique_lock<std::mutex> lock(schedule);
        for (;;) {
            if (completed == target) return {Kind::Stop, -1, nullptr, 0};
            const bool canAdmit = admitted < target - completed;
            ReadyRoots *selected = nullptr;
            const auto consider = [&](ReadyRoots &queue) {
                const Root *candidate = queue.first();
                if (candidate && (!selected || candidate->priority < selected->first()->priority)) selected = &queue;
            };
            consider(evaluated);
            consider(planning);
            if (canAdmit) consider(parked);
            if (free.size) consider(launching);
            if (selected == &evaluated) {
                Root &root = *evaluated.first();
                const int id = pop(root.scored);
                if (root.scored.head < 0) evaluated.take();
                return {Kind::Score, id, nullptr, 0};
            }
            if (selected == &launching) {
                Root &root = *launching.first();
                const int id = free[--free.size];
                Slot &slot = slots[id];
                slot.root = &root;
                slot.trial = root.started++;
                if (root.started == root.planned) launching.take();
                return {Kind::Rollout, id, nullptr, 0};
            }
            if (selected) {
                if (selected == &parked) ++admitted;
                return {Kind::Prepare, -1, &selected->take(), 0};
            }
            if (scored.head >= 0) return {Kind::Score, pop(scored), nullptr, 0};
            if (free.size && resume.size) {
                const int id = free[--free.size];
                slots[id].source.reset(resume[--resume.size]);
                return {Kind::Resume, id, nullptr, 0};
            }
            if (free.size && roots.size < (std::size_t)capacity && canAdmit) {
                const int id = free[--free.size];
                if (availableSources.size) slots[id].source.reset(availableSources[--availableSources.size]);
                return {Kind::Main, id, nullptr, ordinal++};
            }
            available.wait(lock);
        }
    }

    void park(int id) {
        Slot &slot = slots[id];
        Root *root = new Root(slot.source);
        {
            std::lock_guard<std::mutex> lock(schedule);
            root->priority = rootId++;
            root->resident = roots.size;
            roots.push_back(root);
            parked.add(*root);
            free.push_back(id);
        }
        available.notify_one();
    }

    void retire(Root &root, bool accepted) {
        if (accepted) {
            const int best = root.search.best();
            assert_(best >= 0, "CRN 缺少可选招法");
            const thrp::Move move = root.search.result.arms[best].move;
            root.sample->complete(root.worlds, root.search.result, move);
            GamePlay().play(root.source->match, move);
        } else root.source->needsInference = true;
        bool done;
        {
            std::lock_guard<std::mutex> lock(schedule);
            Root *last = roots[roots.size - 1];
            roots[root.resident] = last;
            last->resident = root.resident;
            --roots.size;
            --admitted;
            if (accepted) {
                SampleRecord *next = root.sample.release();
                if (tail) tail->next = next;
                else writes = next;
                tail = next;
                ++completed;
            }
            resume.push_back(root.source.release());
            done = completed == target;
        }
        delete &root;
        if (done) available.notify_all();
        else available.notify_one();
        if (accepted) written.notify_one();
    }

    void prepare(Root &root) {
        if (!root.sample) {
            const Source &source = *root.source;
            root.worlds.prepare(source.match.board(), source.opening.gameSeed, source.match.paid());
            root.worlds.ensure(4);
            if (!root.worlds.worlds.size) {
                retire(root, false);
                return;
            }
            root.sample.reset(new SampleRecord(source.match, source.opening, source.ordinal, source.turn.candidates, source.input));
            const vector<SampleRecord::Candidate> &candidates = root.sample->candidates;
            for (int i = 0; i < (int)candidates.size; ++i) {
                const SampleRecord::Candidate &candidate = candidates[i];
                if (candidate.alive) root.search.result.arms.push_back(candidate.move);
            }
        }
        for (;;) {
            const vector<RolloutSearch::Job> &round = root.search.plan();
            if (!round.size) {
                retire(root, true);
                return;
            }
            int wanted = 0;
            for (int i = 0; i < (int)round.size; ++i) wanted = std::max(wanted, round[i].world + 1);
            root.worlds.ensure(wanted);
            if ((int)root.worlds.worlds.size >= wanted) break;
        }
        const int planned = root.search.jobs().size;
        {
            std::lock_guard<std::mutex> lock(schedule);
            root.planned = planned;
            root.started = 0;
            launching.add(root);
        }
        for (int i = 0; i < std::min(planned, config.workers); ++i) available.notify_one();
    }

    void finish(int id) {
        Slot &slot = slots[id];
        if (!slot.root) {
            {
                std::lock_guard<std::mutex> lock(schedule);
                availableSources.push_back(slot.source.release());
                free.push_back(id);
            }
            available.notify_one();
            return;
        }
        Root &root = *slot.root;
        const RolloutSearch::Job &job = root.search.jobs()[slot.trial];
        const int paid = slot.match().paid(), bv = root.worlds.worlds[job.world].bv;
        const Game::State end = slot.match().state();
        const unsigned char code = end == Game::State::Lost ? 0 : end == Game::State::Won && paid <= bv ? paid : 255;
        std::unique_lock<std::mutex> results(root.results);
        const bool roundComplete = root.search.receive(slot.trial, code);
        {
            std::lock_guard<std::mutex> lock(schedule);
            ++executed;
            slot.root = nullptr;
            free.push_back(id);
            // 整轮结果已经提交，释放根结果锁后才能公布下一轮。
            results.unlock();
            if (roundComplete) planning.add(root);
        }
        available.notify_one();
    }

    void work() {
        FloatingPoint().initializeThread();
        InferReservoir::Input &scratch = Sampler().getWorkspace().input;
        GamePlay play;
        InferReservoir reservoir;
        for (;;) {
            using Kind = Task::Kind;
            const Task task = take();
            if (task.kind == Kind::Stop) return;
            if (task.kind == Kind::Prepare) {
                prepare(*task.root);
                continue;
            }
            const int id = task.slot;
            Slot &slot = slots[id];
            if (task.kind == Kind::Main) {
                if (slot.source) slot.source->reopen(task.ordinal);
                else slot.source.reset(new Source(task.ordinal));
            } else if (task.kind == Kind::Rollout) {
                Root &root = *slot.root;
                const RolloutSearch::Job &job = root.search.jobs()[slot.trial];
                const CompatibleWorlds::World &world = root.worlds.worlds[job.world];
                if (!slot.rollout) slot.rollout.reset(new GamePlay::Match);
                play.startRollout(*slot.rollout, root.source->match, world.mines, world.bv, root.search.result.arms[job.arm].move);
            }
            GamePlay::Turn &turn = slot.root ? slot.rolloutTurn : slot.source->turn;
            InferReservoir::Input &input = slot.root ? scratch : slot.source->input;
            if (task.kind == Kind::Resume && slot.source->needsInference) slot.source->needsInference = false;
            else {
                if (task.kind == Kind::Score) play.play(slot.match(), turn);
                if (!play.nextDecision(slot.match(), turn, input)) {
                    finish(id);
                    continue;
                }
                if (!slot.root && CompatibleWorlds().uniform(slot.source->random, 10) == 0) {
                    park(id);
                    continue;
                }
            }
            const unsigned long long priority = slot.root ? slot.root->priority : std::numeric_limits<unsigned long long>::max();
            reservoir.submit(pool, id, turn.candidates, input, turn.logits, priority);
        }
    }

    void receive() {
        InferReservoir reservoir;
        int id;
        while (reservoir.receive(pool, id)) {
            {
                std::lock_guard<std::mutex> lock(schedule);
                Slot &slot = slots[id];
                if (slot.root) {
                    if (slot.root->scored.head < 0) evaluated.add(*slot.root);
                    push(slot.root->scored, id);
                } else push(scored, id);
            }
            available.notify_one();
        }
    }

    void write() {
        Clock::time_point next = Clock::now() + std::chrono::seconds(10);
        std::unique_ptr<SampleRecord> batch[ShardOutput::recordsPerShard];
        unsigned int buffered = 0;
        for (;;) {
            unsigned long long samples, rollouts;
            {
                std::unique_lock<std::mutex> lock(schedule);
                written.wait_until(lock, next, [&] { return writes || writingDone; });
                if (!writes && writingDone) break;
                if (writes) {
                    SampleRecord *record = writes;
                    writes = record->next;
                    record->next = nullptr;
                    if (!writes) tail = nullptr;
                    batch[buffered++].reset(record);
                }
                samples = completed;
                rollouts = executed;
            }
            if (buffered == ShardOutput::recordsPerShard) {
                output.write(batch, buffered);
                for (std::unique_ptr<SampleRecord> &record : batch) record.reset();
                buffered = 0;
            }
            const Clock::time_point now = Clock::now();
            if (now >= next) {
                const double seconds = std::chrono::duration<double>(now - started).count();
                std::printf("samples=%llu/%llu executedRollouts=%llu seconds=%.3f\n", samples, target, rollouts, seconds);
                std::fflush(stdout);
                next = now + std::chrono::seconds(10);
            }
        }
        if (buffered) output.write(batch, buffered);
    }
};

MSS_NOINLINE Sampler::Workspace &Sampler::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

void Sampler::sample(const SingleNet &net, const std::filesystem::path &outputDirectory, unsigned long long targetSamples,
                     const Config &config) {
    // 候推理和已提交未收取各留一份执行槽预算，工作线程另占正在推进的槽。
    const long long capacity = 2LL * config.inference.maxPending + config.workers;
    assert_(config.workers > 0 && capacity <= std::numeric_limits<int>::max(), "采样线程数或执行槽数量无效");
    Run::ShardOutput output(outputDirectory);
    std::printf("startingSamples=%llu targetSamples=%llu workers=%d batchSize=%d\n", output.samples, targetSamples, config.workers, config.inference.batchSize);
    std::fflush(stdout);
    if (output.samples >= targetSamples) return;
    Run run(net, output, targetSamples, config, (int)capacity);
    std::unique_ptr<std::thread[]> workers(new std::thread[config.workers]);
    std::thread writer, receiver;
    try {
        writer = std::thread([&] {
            try { run.write(); } catch (const std::exception &error) { assert_(false, error.what()); }
        });
        receiver = std::thread([&] { run.receive(); });
        for (int i = 0; i < config.workers; ++i) {
            workers[i] = std::thread([&] {
                try { run.work(); } catch (const std::exception &error) { assert_(false, error.what()); }
            });
        }
    } catch (const std::exception &error) {
        assert_(false, error.what());
    }
    for (int i = 0; i < config.workers; ++i) workers[i].join();
    InferReservoir().close(run.pool);
    receiver.join();
    {
        std::lock_guard<std::mutex> lock(run.schedule);
        run.writingDone = true;
    }
    run.written.notify_one();
    writer.join();
    const double elapsed = std::chrono::duration<double>(Run::Clock::now() - run.started).count();
    std::printf("{\"finishedSamples\":%llu,\"executedRollouts\":%llu,\"wallSeconds\":%.6f}\n", output.samples, run.executed, elapsed);
}

} // 命名空间 mss::nn_trainer
