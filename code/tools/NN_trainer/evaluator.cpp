#include "evaluator.h"

#include "algo/thrp_engine/bruteforce/scoring.h"
#include "core/assert.h"
#include "core/compiler.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <locale>
#include <numeric>
#include <sstream>
#include <string_view>

namespace mss::nn_trainer {

using GameResult = ParallelGameRunner::GameResult;

struct Evaluator::Workspace {
    struct Score {
        double exp, ceff;
    };

    struct Statistics {
        double mean, trim5, trim20, ceff, winRate, seconds;
        int wins, atLeast150, atLeast160, atLeast170;
    };

    vector<U128> seeds;
    vector<GameResult> results[2];
    vector<Score> scores[2];
    vector<double> ordered;
};

MSS_NOINLINE Evaluator::Workspace &Evaluator::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

Evaluator::EvalReport Evaluator::evaluate(const Policy &policy, const Games &games, const ParallelGameRunner::Config &config) {
    return evaluatePolicies(policy, nullptr, games, config);
}

Evaluator::EvalReport Evaluator::evaluate(const Policy &first, const Policy &second, const Games &games, const ParallelGameRunner::Config &config) {
    return evaluatePolicies(first, &second, games, config);
}

Evaluator::EvalReport Evaluator::evaluatePolicies(const Policy &first, const Policy *second, const Games &games,
                                                  const ParallelGameRunner::Config &config) {
    using Clock = std::chrono::steady_clock;
    Workspace &workspace = getWorkspace();
    vector<U128> &seeds = workspace.seeds;
    vector<GameResult> (&results)[2] = workspace.results;
    vector<Workspace::Score> (&scores)[2] = workspace.scores;
    vector<double> &ordered = workspace.ordered;
    const ParallelGameRunner::FreshGames *fresh = std::get_if<ParallelGameRunner::FreshGames>(&games);
    if (!fresh) {
        std::ifstream in(std::get<std::filesystem::path>(games), std::ios::binary);
        assert_((bool)in, "评测回放报告不可读");
        const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        std::string_view remaining(text);
        const auto space = [&] {
            const std::size_t at = remaining.find_first_not_of(" \r\n\t");
            remaining.remove_prefix(at == std::string_view::npos ? remaining.size() : at);
        };
        const auto consume = [&](char token) {
            space();
            if (!remaining.starts_with(token)) return false;
            remaining.remove_prefix(1);
            return true;
        };
        const auto expect = [&](char token) { assert_(consume(token), "评测报告 JSON 结构无效"); };
        const auto string = [&]() -> std::string_view {
            expect('"');
            const std::string_view contents = remaining;
            for (std::size_t i = 0; i < contents.size(); ++i) {
                if (contents[i] == '\\') ++i;
                else if (contents[i] == '"') {
                    remaining.remove_prefix(i + 1);
                    return contents.substr(0, i);
                }
            }
            assert_(false, "评测报告字符串不完整");
            __builtin_unreachable();
        };
        const auto skipValue = [&](const auto &recur) -> void {
            space();
            assert_(!remaining.empty(), "评测报告字段值缺失");
            if (remaining.starts_with('"')) string();
            else if (consume('[')) {
                if (!consume(']')) {
                    do recur(recur); while (consume(','));
                    expect(']');
                }
            } else if (consume('{')) {
                if (!consume('}')) {
                    do { string(); expect(':'); recur(recur); } while (consume(','));
                    expect('}');
                }
            } else {
                const std::size_t end = remaining.find_first_of(" ,]}\t\r\n");
                assert_(end != 0, "评测报告字段值无效");
                remaining.remove_prefix(end == std::string_view::npos ? remaining.size() : end);
            }
        };
        seeds.resize(0);
        bool listed = false, statistics = false;
        expect('{');
        do {
            const std::string_view name = string();
            expect(':');
            if (name == "games") {
                assert_(!listed, "评测报告含多个对局列表");
                listed = true;
                expect('[');
                do {
                    expect('{');
                    bool seeded = false, scored = false;
                    do {
                        const std::string_view field = string();
                        expect(':');
                        if (field == "gameSeed") {
                            assert_(!seeded, "评测报告同一局含重复种子");
                            const std::string_view seed = string();
                            assert_(seed.size() == 32, "评测报告种子必须为 128 位");
                            U128 value;
                            const char *mid = seed.data() + 16, *end = mid + 16;
                            const std::from_chars_result hi = std::from_chars(seed.data(), mid, value.hi, 16);
                            const std::from_chars_result lo = std::from_chars(mid, end, value.lo, 16);
                            assert_(hi.ec == std::errc{} && hi.ptr == mid && lo.ec == std::errc{} && lo.ptr == end,
                                    "评测报告种子不是十六进制");
                            seeds.push_back(value);
                            seeded = true;
                        } else {
                            space();
                            if (field == "scores") scored = remaining.starts_with('[');
                            skipValue(skipValue);
                        }
                    } while (consume(','));
                    expect('}');
                    assert_(seeded && scored, "评测报告缺少逐局种子或成绩");
                } while (consume(','));
                expect(']');
            } else {
                if (name == "statistics") {
                    space();
                    assert_(!statistics && remaining.starts_with('['), "评测统计字段无效");
                    statistics = true;
                }
                skipValue(skipValue);
            }
        } while (consume(','));
        expect('}');
        space();
        assert_(listed && statistics && remaining.empty(), "无法回放该评测报告");
    }
    const int count = fresh ? fresh->count : (int)seeds.size;
    assert_(count > 0, "评测须至少一盘");
    const Policy *policies[]{&first, second};
    const int policyCount = second ? 2 : 1;
    Workspace::Statistics statistics[2]{};
    ParallelGameRunner runner;
    ordered.resize(count);
    for (int slot = 0; slot < policyCount; ++slot) {
        vector<GameResult> &played = results[slot];
        vector<Workspace::Score> &points = scores[slot];
        Workspace::Statistics &stats = statistics[slot];
        played.resize(count);
        points.resize(count);
        const auto capture = [&](const GameResult &result) { played[result.gameIndex] = result; };
        const Clock::time_point start = Clock::now();
        if (fresh && slot == 0) runner.run(*policies[slot], *fresh, config, capture);
        else runner.run(*policies[slot], seeds, config, capture);
        stats.seconds = std::chrono::duration<double>(Clock::now() - start).count();
        if (fresh && second && slot == 0) {
            seeds.resize(count);
            for (int i = 0; i < count; ++i) seeds[i] = played[i].gameSeed;
        }
        double totalExp = 0, totalCeff = 0;
        for (int i = 0; i < count; ++i) {
            const GameResult &game = played[i];
            const GameResult &base = results[0][i];
            assert_(game.gameSeed == base.gameSeed && game.bv == base.bv, "同盘评测种子或 3BV 不同");
            Workspace::Score &score = points[i];
            score = {};
            if (game.won) {
                const double efficiency = 100.0 * game.bv / game.paid;
                score.exp = std::exp2(20.0 * (game.bv - game.paid) / game.paid);
                score.ceff = thrp::Scoring().score(game.bv, game.paid, 16, 16, 40, {thrp::Scoring::Config::Mode::Ceff, 0}).points;
                ++stats.wins;
                stats.atLeast150 += efficiency >= 150;
                stats.atLeast160 += efficiency >= 160;
                stats.atLeast170 += efficiency >= 170;
            }
            totalExp += score.exp;
            totalCeff += score.ceff;
            ordered[i] = score.exp;
        }
        std::sort(ordered.data, ordered.data + count);
        const int kept5 = count > 5 ? count - 5 : count, kept20 = count > 20 ? count - 20 : count;
        stats.mean = totalExp / count;
        stats.ceff = totalCeff / count;
        stats.winRate = (double)stats.wins / count;
        stats.trim5 = std::accumulate(ordered.data, ordered.data + kept5, 0.0) / kept5;
        stats.trim20 = std::accumulate(ordered.data, ordered.data + kept20, 0.0) / kept20;
    }
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(17) << "{\"statistics\":[";
    const int gameCount = results[0].size;
    for (int slot = 0; slot < policyCount; ++slot) {
        if (slot) out << ',';
        const Workspace::Statistics &stat = statistics[slot];
        out << "{\"games\":" << gameCount << ",\"mean\":" << stat.mean << ",\"trim5\":" << stat.trim5
            << ",\"trim20\":" << stat.trim20 << ",\"ceff\":" << stat.ceff << ",\"wins\":" << stat.wins
            << ",\"winRate\":" << stat.winRate << ",\"atLeast150\":" << stat.atLeast150
            << ",\"atLeast160\":" << stat.atLeast160 << ",\"atLeast170\":" << stat.atLeast170
            << ",\"seconds\":" << stat.seconds << '}';
    }
    out << "],\"games\":[\n";
    for (int i = 0; i < gameCount; ++i) {
        if (i) out << ",\n";
        const U128 seed = results[0][i].gameSeed;
        out << "{\"gameSeed\":\"" << std::hex << std::setfill('0') << std::setw(16) << seed.hi
            << std::setw(16) << seed.lo << std::dec << "\",\"scores\":[";
        for (int slot = 0; slot < policyCount; ++slot) {
            if (slot) out << ',';
            const GameResult &game = results[slot][i];
            const Workspace::Score &score = scores[slot][i];
            out << "{\"won\":" << (game.won ? "true" : "false") << ",\"bv\":" << game.bv << ",\"paid\":" << game.paid
                << ",\"exp\":" << score.exp << ",\"ceff\":" << score.ceff << '}';
        }
        out << "]}";
    }
    out << "\n]}\n";
    return out.str();
}

} // 命名空间 mss::nn_trainer
