#include "ui/internal/session.h"

#include <algorithm>
#include <atomic>
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#endif
#include <charconv>
#include <cmath>
#include <limits>
#include <memory>
#include <random>
#include <thread>
#include <vector>

#include "algo/thrp_engine/base/three_bv.h"
#include "algo/thrp_engine/base/topology.h"
#include "algo/thrp_engine/board_gen/eff_board_gen.h"
#include "algo/thrp_engine/dom/dom_solver.h"
#include "algo/winrate_engine/long_term_risk/long_term_risk.h"
#include "core/algorithm/rng.h"
#include "ui/internal/codec.h"
#include "ui/internal/json.h"

namespace mss::ui {

struct Session::State {
    using Cell = probability::ObservedBoard::CellState;
    using Kind = Review::Action::Kind;
    using Json = JsonValue::Kind;
    using Win = WinRate::Result::Engine;
    using Eff = ThrP::Result::Engine;

    struct Search {
        Position::Pool pool;
        std::unique_ptr<Position::State> position;
        void reset() {
            position.reset();
            pool.clear();
        }
    };

    struct Analysis {
        AnalysisState board;
        Search probability, win, thr;
        winrate::LongTermRisk::Pool riskPool;
        Position::CheckError error;
        winrate::AnytimeSearch::Pool anytime;
        thrp::BruteForce::Pool exact;
        WinRate::Result winResult;
        ThrP::Result thrResult;
        bool hasWin, hasThr;

        Analysis() : board{}, error(Position::CheckError::None), hasWin(false), hasThr(false) {}
        void invalidate(bool observation, bool candidatesChanged) {
            exact.clear();
            thr.reset();
            hasThr = false;
            thrResult = {};
            if (observation || candidatesChanged) {
                anytime.clear();
                win.reset();
                hasWin = false;
                winResult = {};
            }
            if (observation) {
                riskPool.clear();
                probability.reset();
            }
        }
    } draft, playSearch;

    struct Finder {
        enum class Status { Idle, Searching, Found, Stopped };
        Status status;
        int rows, cols, mines, threads;
        thrp::EffBoardGen::Config config;
        thrp::EffBoardGen::Result result;
        Finder() : status(Status::Idle), rows(0), cols(0), mines(0), threads(1), config{} {}
    } finder;

    struct Replay {
        PlayState stream;
        std::unique_ptr<Game> scoring, browsing;
        vector<Review::Frame> frames;
        int scored, cursor, viewing;
        Replay() : stream{}, scored(0), cursor(0), viewing(0) {}
    } review;

    int task;
#ifndef __EMSCRIPTEN__
    std::atomic<int> stopped;
    std::atomic<long long> attempts, domCalls;
    std::atomic<int> active, snapshotTask, snapshotDetail;
    std::atomic<std::shared_ptr<const std::string>> snapshot;
#endif

#ifdef __EMSCRIPTEN__
    int flags() const {
        return EM_ASM_INT({ return Module.control ? Atomics.load(Module.control, 0) : 0; });
    }
#endif

    bool running() const {
#ifdef __EMSCRIPTEN__
        return !task || !(flags() & 1);
#else
        return !task || stopped.load(std::memory_order_relaxed) != task;
#endif
    }

#ifdef __EMSCRIPTEN__
    bool finding(long long count, long long calls) const {
        const int bits = flags();
        if (bits & 1) return false;
        if (bits & 2) {
            EM_ASM({
                const a = Module.control;
                Atomics.store(a, 2, $0);
                Atomics.store(a, 3, $1);
                Atomics.store(a, 4, $2);
                Atomics.store(a, 5, $3);
                Atomics.and(a, 0, ~2);
            }, (unsigned)count, (unsigned)(count >> 32), (unsigned)calls, (unsigned)(calls >> 32));
        }
        return true;
    }
#else
    void progress(long long count, long long calls) {
        attempts.store(count, std::memory_order_relaxed);
        domCalls.store(calls, std::memory_order_relaxed);
    }
#endif

    void respond(Analysis &analysis, bool win) {
#ifdef __EMSCRIPTEN__
        if ((flags() & 3) != 2) return;
        const int detail = EM_ASM_INT({
            const a = Module.control;
            Atomics.and(a, 0, ~2);
            return Atomics.load(a, 1);
        });
#else
        if (snapshotTask.load(std::memory_order_relaxed) != task) return;
        snapshotTask.exchange(0, std::memory_order_acquire);
        const int detail = snapshotDetail.load(std::memory_order_relaxed);
#endif
        if (!win) ThrP().advance(0, analysis.exact, analysis.thrResult);
        publish(analysis, win, detail);
    }

    void publish(const Analysis &analysis, bool win, int detail) {
        JsonWriter out;
        if (win) writeWin(analysis, out, &detail);
        else writeThr(analysis, out, &detail);
#ifdef __EMSCRIPTEN__
        EM_ASM({ postMessage({snapshot: JSON.parse(UTF8ToString($0))}); }, out.text().c_str());
#else
        snapshot.store(std::make_shared<const std::string>(out.text()));
#endif
    }

    PlayState play;
    vector<int> opening; // 仅当前找盘对局持有，不写入分享码。
    std::unique_ptr<Game> game;
    EditorState editor;
    std::unique_ptr<thrp::Network::Model> model;
    thrp::Topology topology;
    int exploded;
    JsonValue input;
    vector<int> requested, safe;
    vector<thrp::Move> moves;
    DynamicBitset seen;

#ifndef __EMSCRIPTEN__
    State() : task(0), stopped(0), attempts(0), domCalls(0), active(0), snapshotTask(0), snapshotDetail(-1),
              play{}, editor{}, exploded(-1) {}
#else
    State() : task(0), play{}, editor{}, exploded(-1) {}
#endif

    int field(int id, const char *key) const {
        return id >= 0 && input[id].kind == Json::Object ? input.find(id, key) : -1;
    }
    int field(const char *key) const { return field(0, key); }
    std::string text(int id) const { return id >= 0 && input[id].kind == Json::String ? input.value(id) : ""; }
    bool number(int id, int &out) const {
        long long value = 0;
        if (id < 0 || !input.integer(id, value) || value < 0 || value > (std::numeric_limits<int>::max)()) return false;
        out = (int)value;
        return true;
    }
    bool count(int id, unsigned long long &value) const {
        if (id < 0) return false;
        if (input[id].kind != Json::String) return input.unsignedInteger(id, value);
        const std::string s = input.value(id);
        const auto [end, error] = std::from_chars(s.data(), s.data() + s.size(), value);
        return error == std::errc() && end == s.data() + s.size();
    }
    bool budget(int id, long long &value) const {
        unsigned long long n = 0;
        if (!count(id, n) || n > (std::numeric_limits<long long>::max)()) return false;
        value = (long long)n;
        return true;
    }
    bool spec(int id, int &rows, int &cols, int &mines) const {
        return number(field(id, "rows"), rows) && rows && rows <= 100 && number(field(id, "cols"), cols) &&
               cols && cols <= 100 && number(field(id, "mines"), mines) && mines <= rows * cols;
    }
    bool seed(int id, U128 &out) const {
        const std::string s = text(id);
        if (s.size() != 32) return false;
        const char *p = s.data();
        const auto [hi, a] = std::from_chars(p, p + 16, out.hi, 16);
        const auto [lo, b] = std::from_chars(p + 16, p + 32, out.lo, 16);
        return hi == p + 16 && lo == p + 32 && a == std::errc() && b == std::errc();
    }
    U128 randomSeed() const {
        std::random_device random;
        return {((unsigned long long)random() << 32) | random(), ((unsigned long long)random() << 32) | random()};
    }
    bool ratio(int id, thrp::Ratio &out) const {
        int n = 0, d = 0;
        if (!number(field(id, "numerator"), n) || !number(field(id, "denominator"), d) || !d) return false;
        out = thrp::Ratio(n, d);
        return true;
    }
    bool layout(int id, int rows, int cols, int mines, Grid<char> &out) const {
        const std::string s = text(id);
        if ((int)s.size() != rows * cols || s.find_first_not_of("01") != std::string::npos ||
            std::count(s.begin(), s.end(), '1') != mines) return false;
        out.resize(rows, cols, 0);
        for (int i = 0; i < rows * cols; ++i) out[0][i] = s[i] - '0';
        return true;
    }
    bool bits(int id, int size, DynamicBitset &out) const {
        if (id < 0 || input[id].kind != Json::Array) return false;
        out.resize(size);
        out.clear();
        for (int i = id + 1; i < input[id].end; i = input[i].end) {
            int cell = 0;
            if (!number(i, cell) || cell >= size || out.test(cell)) return false;
            out.set(cell);
        }
        return true;
    }
    bool action(int id, int size, Review::Action &out) const {
        const std::string kind = text(field(id, "kind"));
        if (kind == "open") out.kind = Kind::Open;
        else if (kind == "flag") out.kind = Kind::Flag;
        else if (kind == "unflag") out.kind = Kind::Unflag;
        else if (kind == "chord") out.kind = Kind::Chord;
        else return false;
        return number(field(id, "cell"), out.cell) && out.cell < size;
    }
    void large(JsonWriter &out, unsigned long long n) const {
        if (n > 9007199254740991ULL) out.string(std::to_string(n));
        else out.unsignedInteger(n);
    }
    void dimensions(JsonWriter &out, int rows, int cols, int mines) const {
        out.key("rows"); out.integer(rows);
        out.key("cols"); out.integer(cols);
        out.key("mines"); out.integer(mines);
    }
    std::string layoutText(const Grid<char> &grid) const {
        std::string s(grid.rows() * grid.cols(), '0');
        for (int i = 0; i < grid.rows() * grid.cols(); ++i) s[i] += grid[0][i];
        return s;
    }
    void writeLayout(JsonWriter &out, const Grid<char> &grid, int mines) const {
        out.object();
        dimensions(out, grid.rows(), grid.cols(), mines);
        out.key("layout"); out.string(layoutText(grid));
        out.end();
    }
    void writeMove(JsonWriter &out, const thrp::Move &move) const {
        out.object();
        out.key("kind"); out.string(move.kind == thrp::Move::Kind::Open ? "open" : "chord");
        out.key("cell"); out.integer(move.cell);
        out.key("addFlags"); out.integer(move.addFlags);
        out.key("removeFlags"); out.integer(move.removeFlags);
        out.end();
    }
    void writeBits(JsonWriter &out, const DynamicBitset &mask) const {
        out.array();
        mask.forEachSetBit([&](int i) { out.integer(i); });
        out.end();
    }
    void writeBoard(JsonWriter &out, const AnalysisState &b) const {
        out.object();
        dimensions(out, b.rows, b.cols, b.mines);
        out.key("cells"); out.string(std::string(b.cells[0], b.rows * b.cols));
        out.key("flags"); writeBits(out, b.flags);
        out.key("candidates"); writeBits(out, b.candidates);
        out.key("opens"); out.integer(b.opens);
        out.end();
    }
    AnalysisState visible(const Game &source) const {
        const Position::State &p = source.position();
        const int rows = p.board.cells.rows(), cols = p.board.cells.cols();
        AnalysisState b{rows, cols, p.board.totalMines, Grid<char>(rows, cols, '?'), p.flags, p.opens, {}};
        for (int i = 0; i < rows * cols; ++i) b.cells[0][i] = "012345678?MS"[(int)p.board.cells[0][i]];
        return b;
    }
    void writeProbability(JsonWriter &out, const Position::State &p, const Position::Pool &pool,
                          const Position::ProbabilityResult &result) const {
        const int size = p.board.cells.rows() * p.board.cells.cols();
        auto risk = [&](int i) {
            return probability::Probability().mineProbability(result.boxes, pool.probabilities, i, p.basic, p.structure);
        };
        out.key("totalWays");
        if (result.totalWays > 9007199254740991.L) {
            // 部分目标的浮点文本转换会先缩为 double。先在原精度内缩放，再按十进制串传递。
            long double ways = result.totalWays;
            int zeros = 0;
            while (ways >= 1e18L) {
                ways /= 10;
                ++zeros;
            }
            std::string digits = std::to_string((unsigned long long)std::round(ways));
            digits.append(zeros, '0');
            out.string(digits);
        } else out.number((double)result.totalWays);
        out.key("mineProbability"); out.array();
        for (int i = 0; i < size; ++i) {
            if (probability::ObservedBoard().isNumber(p.board.cells[0][i])) out.null();
            else out.number((double)risk(i));
        }
        out.end();
    }
    bool playProbability(JsonWriter &out) {
        Position::State &p = game->position();
        Position::Pool &pool = game->positions();
        const Position::ProbabilityResult result = Position().analyzeProbability(p, pool);
        if (!std::isfinite(result.totalWays)) return false;
        out.object();
        writeProbability(out, p, pool, result);
        out.end();
        return true;
    }
    void writePlay(JsonWriter &out) {
        out.object();
        out.key("board"); writeBoard(out, visible(*game));
        out.key("state"); out.string(game->state() == Game::State::Running ? "Running" : game->state() == Game::State::Won ? "Won" : "Lost");
        out.key("generated"); out.boolean(game->generated());
        out.key("cursor"); out.integer(play.cursor);
        out.key("length"); out.integer(play.actions.size);
        out.key("actions"); out.array();
        for (int i = 0; i < play.actions.size; ++i) {
            const Review::Action &action = play.actions[i];
            out.object();
            out.key("kind"); out.string(action.kind == Kind::Open ? "open" : action.kind == Kind::Chord ? "chord" :
                                        action.kind == Kind::Flag ? "flag" : "unflag");
            out.key("cell"); out.integer(action.cell);
            out.end();
        }
        out.end();
        if (!play.cursor && opening.size) {
            out.key("opening"); out.array();
            for (int i = 0; i < opening.size; ++i) out.integer(opening[i]);
            out.end();
        }
        const int request = field("probability");
        if (request >= 0 && input.value(request) == "true" && game->state() == Game::State::Running && play.rows * play.cols <= 1024) {
            out.key("probability");
            if (!playProbability(out)) out.null();
        }
        out.key("clicks"); out.integer(game->clicks());
        if (game->state() != Game::State::Running) {
            out.key("layout"); out.string(layoutText(game->mines()));
            out.key("threeBV"); out.integer(thrp::ThreeBV().threeBV(game->mines()));
            out.key("solvedThreeBV"); out.integer(thrp::ThreeBV().solvedThreeBV(game->mines(), game->position().board));
            if (game->state() == Game::State::Lost) {
                out.key("exploded"); out.integer(exploded);
            }
        }
        out.end();
    }

    Game *create(const PlayState &s) const {
        if (s.layout.rows()) return new Game(s.layout);
        return new Game(s.rows, s.cols, s.mines, randomSeed());
    }
    bool apply(Game &g, Review::Action a, int &hit) {
        if (g.state() != Game::State::Running) return false;
        if (a.kind == Kind::Flag) return g.flag(a.cell);
        if (a.kind == Kind::Unflag) return g.unflag(a.cell);
        const probability::ObservedBoard::Result &board = g.position().board;
        if (a.kind == Kind::Open) {
            if (g.flags().test(a.cell) || probability::ObservedBoard().isNumber(board.cells[0][a.cell])) return false;
            const auto [row, col] = board.pos(a.cell);
            if (g.play(col, row) == 9) hit = a.cell;
            return true;
        }
        if (!g.chord(a.cell)) return false;
        if (g.state() == Game::State::Lost) {
            topology.reset(board.cells.rows(), board.cells.cols());
            for (int n : topology.adjacent(a.cell))
                if (!g.flags().test(n) && g.mines()[0][n]) {
                    hit = n;
                    break;
                }
        }
        return true;
    }
    void seek(int cursor) {
        while (play.cursor > cursor) {
            game->undo();
            --play.cursor;
        }
        while (play.cursor < cursor) apply(*game, play.actions[play.cursor++], exploded);
    }
    void begin(const PlayState &s, int cursor) {
        opening.clear();
        play = s;
        game.reset(create(play));
        game->enableUndo();
        play.cursor = 0;
        seek(cursor);
    }
    bool record(Review::Action a) {
        if (a.kind == Kind::Open && !game->generated() && !game->flags().test(a.cell)) {
            // 在 Game 记录首击之前布雷，撤销首击也不改变这张雷图。
            game->generate(a.cell);
            play.layout = game->mines();
        }
        if (!apply(*game, a, exploded)) return false;
        play.actions.resize(play.cursor);
        play.actions.push_back(a);
        ++play.cursor;
        return true;
    }
    template <typename Callback>
    void automatic(Game &board, Callback emit) {
        // 使用引擎给出的必安格，逐次交由 Game 揭格，以保留每次实际执行的原始操作。
        while (board.state() == Game::State::Running) {
            safe.clear();
            auto collect = [&](int cell) { if (!board.flags().test(cell)) safe.push_back(cell); };
            Position::State &p = board.position();
            p.basic.safeCells(collect);
            if (!safe.size) {
                const Position::ProbabilityResult probability = Position().analyzeProbability(p, board.positions());
                Position().safeCells(p, probability, board.positions().probabilities, collect);
            }
            if (!safe.size) break;
            for (int i = 0; i < safe.size && board.state() == Game::State::Running; ++i) emit(safe[i]);
        }
    }

    bool winConfig(int id, WinRate::Config &out) const {
        if (id < 0 || input[id].kind != Json::Object) return false;
        const int exact = field(id, "exact"), any = field(id, "anytime");
        if (exact >= 0) {
            using Config = winrate::BruteForce::Config;
            Config &b = out.exact.emplace();
            const std::string mode = text(field(exact, "rootMode"));
            if (mode == "Best") b.rootMode = Config::RootMode::Best;
            else if (mode == "All") b.rootMode = Config::RootMode::All;
            else return false;
            unsigned long long bytes = 0;
            if (!number(field(exact, "layoutLimit"), b.layoutLimit) || !b.layoutLimit ||
                !number(field(exact, "threads"), b.threads) || !b.threads || !count(field(exact, "cacheMemoryLimit"), bytes)) return false;
            b.cacheMemoryLimit = bytes;
        }
        if (any >= 0) {
            winrate::AnytimeSearch::Config &a = out.anytime.emplace();
            if (!number(field(any, "rootWidth"), a.rootWidth) || !a.rootWidth ||
                !number(field(any, "secondWidth"), a.secondWidth) || !a.secondWidth ||
                !number(field(any, "deeperWidth"), a.deeperWidth) || !a.deeperWidth ||
                !number(field(any, "templatePrefix"), a.templatePrefix) || !a.templatePrefix ||
                a.templatePrefix > winrate::TemplateData().count()) return false;
            int risk = field(any, "risk");
            if (risk >= 0) {
                winrate::AnytimeSearch::Config::Risk &r = a.risk.emplace();
                if (!number(field(risk, "coarsePrefix"), r.coarsePrefix) || !r.coarsePrefix ||
                    r.coarsePrefix > winrate::TemplateData().count() || !number(field(risk, "eventLimit"), r.eventLimit) || !r.eventLimit) return false;
            }
            const int limit = field(any, "recommendationBudget");
            if (limit >= 0 && !budget(limit, a.recommendationBudget.emplace())) return false;
        }
        return true;
    }
    bool thrConfig(int id, int rows, int cols, int mines, ThrP::Config &out) const {
        const std::string fallback = text(field(id, "fallback"));
        if (fallback == "Network" || fallback == "PreferNetwork") {
            if (model && thrp::Network().supports(rows, cols, mines)) {
                out = ThrP::Config(thrp::Network::Config(rows, cols));
                const int win = field(id, "winRate");
                if (win >= 0 && !winConfig(win, out.winRate)) return false;
                if (out.winRate.anytime.hasValue() && !out.winRate.anytime->recommendationBudget.hasValue()) return false;
            }
        } else if (fallback == "JavaSafeEff") {
            thrp::JavaSafeEff::Config java;
            if (!winConfig(field(id, "winRate"), java.winRate)) return false;
            if (java.winRate.anytime.hasValue() && !java.winRate.anytime->recommendationBudget.hasValue()) return false;
            out = ThrP::Config(java);
        } else if (fallback != "None") return false;
        const int exact = field(id, "exact");
        if (exact < 0) return true;
        thrp::BruteForce::Config &b = out.exact.emplace();
        const std::string mode = text(field(exact, "scoring"));
        if (mode == "ThrP") b.scoring.mode = thrp::Scoring::Config::Mode::ThrpGoal;
        else if (mode == "Eff") b.scoring.mode = thrp::Scoring::Config::Mode::ExpScore;
        else if (mode == "Ceff") b.scoring.mode = thrp::Scoring::Config::Mode::Ceff;
        else if (mode == "ZiniMatch") b.scoring.mode = thrp::Scoring::Config::Mode::ZiniMatch;
        else return false;
        return ratio(field(exact, "minThrP"), b.minThrP) && number(field(exact, "jointLimit"), b.jointLimit) &&
               count(field(exact, "jointMemoryBytes"), b.jointMemoryBytes) && count(field(exact, "queryLimit"), b.queryLimit);
    }

    void set(Analysis &analysis, const AnalysisState &b) {
        const AnalysisState &old = analysis.board;
        const bool changed = b.rows != old.rows || b.cols != old.cols || b.mines != old.mines ||
                             !std::equal(b.cells[0], b.cells[0] + b.rows * b.cols, old.cells[0]);
        const bool candidatesChanged = !(b.candidates == old.candidates);
        if (changed || candidatesChanged || b.opens != old.opens || !(b.flags == old.flags))
            analysis.invalidate(changed, candidatesChanged);
        analysis.board = b;
    }
    bool edit(bool replace) {
        AnalysisState b{};
        if (replace) {
            if (!spec(0, b.rows, b.cols, b.mines)) return false;
            const std::string cells = text(field("cells"));
            if ((int)cells.size() != b.rows * b.cols || cells.find_first_not_of("?012345678MS") != std::string::npos) return false;
            b.cells.resize(b.rows, b.cols, '?');
            std::copy(cells.begin(), cells.end(), b.cells[0]);
        } else {
            b = draft.board;
            const int id = field("changes");
            if (id >= 0) {
                if (input[id].kind != Json::Array) return false;
                for (int i = id + 1; i < input[id].end; i = input[i].end) {
                    int cell = 0;
                    const std::string value = text(field(i, "value"));
                    if (!number(field(i, "cell"), cell) || cell >= b.rows * b.cols || value.size() != 1 ||
                        value.find_first_not_of("?012345678MS") != std::string::npos) return false;
                    b.cells[0][cell] = value[0];
                    if (value[0] >= '0' && value[0] <= '8') b.flags.reset(cell);
                }
            }
        }
        const int size = b.rows * b.cols;
        if (field("candidates") >= 0 && !bits(field("candidates"), size, b.candidates)) return false;
        if ((replace || field("flags") >= 0) && !bits(field("flags"), size, b.flags)) return false;
        if ((replace || field("opens") >= 0) && !number(field("opens"), b.opens)) return false;
        if (b.opens > (std::numeric_limits<int>::max)() - b.flags.popcount()) return false;
        for (int i = 0; i < size; ++i)
            if (b.cells[0][i] >= '0' && b.cells[0][i] <= '8' && b.flags.test(i)) return false;
        set(draft, b);
        return true;
    }
    bool check(Analysis &analysis) {
        Search &search = analysis.probability;
        if (!search.position) {
            const AnalysisState &b = analysis.board;
            probability::ObservedBoard::Result board(b.rows, b.cols, b.mines);
            for (int i = 0; i < b.rows * b.cols; ++i) {
                const char c = b.cells[0][i];
                if (c == 'M') board.cells[0][i] = Cell::ForcedMine;
                else if (c == 'S') board.cells[0][i] = Cell::ForcedSafe;
                else if (c >= '0' && c <= '8') board.cells[0][i] = (Cell)(c - '0');
            }
            const Position::CheckedResult checked = Position().analyzeChecked(board, search.pool, search.pool.probabilities);
            analysis.error = checked.error;
            search.position.reset(new Position::State(checked.state));
        }
        return analysis.error == Position::CheckError::None;
    }
    void start(const Analysis &analysis, Search &search, bool playing) {
        search.position.reset(new Position::State(analysis.probability.position->board));
        Position().rebuild(*search.position, search.pool);
        search.position->flags = analysis.board.flags;
        // 游玩时新插但未用过的旗不计击，分析草稿没有用旗历史。
        search.position->usedFlags = playing ? game->position().usedFlags : analysis.board.flags;
        search.position->opens = analysis.board.opens;
    }
    bool targets(const Analysis &analysis, bool win) {
        const int id = field("requested");
        requested.clear();
        const AnalysisState &b = analysis.board;
        const int size = b.rows * b.cols;
        if (id < 0) {
            b.candidates.forEachSetBit([&](int cell) {
                if (!win || !probability::ObservedBoard().isNumber(analysis.probability.position->board.cells[0][cell]))
                    requested.push_back(cell);
            });
            return true;
        }
        if (input[id].kind != Json::Array) return false;
        seen.resize(size);
        seen.clear();
        for (int i = id + 1; i < input[id].end; i = input[i].end) {
            int cell = 0;
            if (!number(i, cell) || cell >= size || seen.test(cell)) return false;
            if (win && probability::ObservedBoard().isNumber(analysis.probability.position->board.cells[0][cell])) return false;
            seen.set(cell);
            requested.push_back(cell);
        }
        return true;
    }
    bool probabilities(bool details, JsonWriter &out, Error &error) {
        if (!check(draft)) {
            if (details) {
                error = Error::InvalidState;
                return false;
            }
            const char *names[] = {"None", "BasicConflict", "MineCountConflict", "ComponentConflict"};
            out.object();
            out.key("totalWays"); out.integer(0);
            out.key("mineProbability"); out.array(); out.end();
            out.key("checkError"); out.string(names[(int)draft.error]);
            out.end();
            return true;
        }
        Search &search = draft.probability;
        Position::State &p = *search.position;
        const Position::ProbabilityResult result = Position().analyzeProbability(p, search.pool);
        out.object();
        if (!std::isfinite(result.totalWays)) {
            error = Error::BudgetExceeded;
            return false;
        }
        if (!details) {
            writeProbability(out, p, search.pool, result);
        } else {
            int cell = 0;
            if (!number(field("cell"), cell) || cell >= p.board.cells.rows() * p.board.cells.cols() || probability::ObservedBoard().isNumber(p.board.cells[0][cell])) return false;
            out.key("cell"); out.integer(cell);
            out.key("mineProbability"); out.number((double)probability::Probability().mineProbability(result.boxes, search.pool.probabilities, cell, p.basic, p.structure));
            const int settings = field("risk");
            if (settings >= 0) {
                winrate::LongTermRisk::Config cfg;
                if (!number(field(settings, "prefix"), cfg.prefix) || !cfg.prefix ||
                    cfg.prefix > winrate::TemplateData().count() ||
                    !number(field(settings, "eventLimit"), cfg.eventLimit) || !cfg.eventLimit) return false;
                winrate::LongTermRisk::Result detail;
                winrate::LongTermRisk().analyze(p, search.pool, cell, cfg, draft.riskPool, detail);
                out.key("risk"); out.object();
                out.key("body"); out.number((double)detail.body);
                out.key("compensation"); out.number((double)detail.compensation);
                out.key("restrictions"); out.array();
                for (int i = 0; i < detail.restrictions.size; ++i) out.number((double)detail.restrictions[i]);
                out.end(); out.end();
            }
            probability::Observe::Result values;
            if (p.board.cells[0][cell] == Cell::ForcedMine) values.probability[9] = 1;
            else Position().observe(p, result, search.pool.probabilities, cell, values);
            out.key("outcomes"); out.array();
            for (long double value : values.probability) out.number((double)value);
            out.end();
        }
        out.end();
        return true;
    }

    const char *name(Win engine) const {
        const char *names[] = {"None", "Safe", "LowRisk", "Anytime", "BruteForce"};
        return names[(int)engine];
    }
    const char *name(Eff engine) const {
        const char *names[] = {"None", "MoveProof", "BruteForce", "JavaSafeEff", "Network", "WinRate"};
        return names[(int)engine];
    }
    const char *name(thrp::Scoring::Config::Mode mode) const {
        const char *names[] = {"Eff", "Ceff", "ThrP", "ZiniMatch"};
        return names[(int)mode];
    }
    void writeWin(const Analysis &analysis, JsonWriter &out, const int *detail) const {
        const WinRate::Result &r = analysis.winResult;
        out.object();
        out.key("engine"); out.string(name(r.engine));
        out.key("searching"); out.boolean(analysis.anytime.searching());
        int recommended = -1;
        if (r.engine == Win::Anytime) {
            const winrate::AnytimeSearch::Result &a = *r.anytime;
            const char *reasons[] = {"None", "Forced", "Semi", "ScoreWins"};
            out.key("reason"); out.string(reasons[(int)a.reason]);
            out.key("completion"); out.string(a.completion == winrate::AnytimeSearch::Result::Completion::Searching ? "Searching" : "Finished");
            out.key("nodes"); large(out, a.nodes);
            out.key("completedDepth"); out.integer(a.completedDepth);
            recommended = a.recommended;
        } else if (r.engine == Win::BruteForce) {
            out.key("nodes"); large(out, r.bruteForce->nodes);
            out.key("layouts"); out.integer(r.bruteForce->layouts);
            recommended = r.bruteForce->recommended;
        } else if (r.engine == Win::LowRisk) recommended = r.lowRisk->recommended;
        out.key("recommended"); out.array();
        if (r.engine == Win::Safe) {
            for (int i = 0; i < r.safe->cells.size; ++i) out.integer(i);
        } else if (recommended >= 0) out.integer(recommended);
        out.end();
        out.key("moves"); out.array();
        auto cell = [&](int id) {
            out.object();
            out.key("cell"); out.integer(id);
        };
        if (r.engine == Win::Safe) {
            for (int i = 0; i < r.safe->cells.size; ++i) {
                cell(r.safe->cells[i]);
                out.end();
            }
        } else if (r.engine == Win::LowRisk) {
            for (int i = 0; i < r.lowRisk->moves.size; ++i) {
                cell(r.lowRisk->moves[i].cell);
                out.key("safety"); out.number((double)r.lowRisk->moves[i].safety);
                out.end();
            }
        } else if (r.engine == Win::BruteForce) {
            for (int i = 0; i < r.bruteForce->moves.size; ++i) {
                cell(r.bruteForce->moves[i].cell);
                out.key("wins"); out.integer(r.bruteForce->moves[i].wins);
                out.end();
            }
        } else if (r.engine == Win::Anytime) {
            using Result = winrate::AnytimeSearch::Result;
            const Result &a = *r.anytime;
            for (int i = 0; i < a.moves.size; ++i) {
                const Result::Move &m = a.moves[i];
                cell(m.cell);
                out.key("value"); out.number((double)m.value);
                out.key("depth"); out.integer(m.depth);
                if (detail && m.cell != *detail) {
                    out.end();
                    continue;
                }
                out.key("outcomes"); out.array();
                for (const Result::Outcome &v : a.outcomes.span(m.outcomes)) {
                    out.object();
                    out.key("digit"); out.integer(v.digit);
                    out.key("value"); out.number((double)v.value);
                    out.end();
                }
                out.end();
                out.key("history"); out.array();
                for (int j = m.firstLayer; j >= 0; j = a.history.data[j].next) {
                    out.object();
                    out.key("depth"); out.integer(a.history.data[j].depth);
                    out.key("value"); out.number((double)a.history.data[j].value);
                    out.end();
                }
                out.end();
                out.end();
            }
        }
        out.end();
        out.end();
    }
    void writeThr(const Analysis &analysis, JsonWriter &out, const int *detail) const {
        using Result = thrp::BruteForce::Result;
        const ThrP::Result &r = analysis.thrResult;
        out.object();
        out.key("engine"); out.string(name(r.engine));
        out.key("searching"); out.boolean(analysis.exact.searching());
        if (r.outOfRange) {
            out.key("outOfRange"); out.boolean(true);
        }
        int recommended = -1;
        if (r.engine == Eff::MoveProof) {
            const char *kinds[] = {"LocalCheck", "IsolatedIsland", "UniqueCandidate"};
            out.key("kind"); out.string(kinds[(int)r.moveProof->kind]);
            recommended = 0;
        } else if (r.engine == Eff::WinRate) {
            recommended = 0;
        } else if (r.engine == Eff::JavaSafeEff) {
            out.key("source"); out.string(r.javaSafeEff->source == thrp::JavaSafeEff::Result::Source::SafeEff ? "SafeEff" : "WinRate");
            recommended = 0;
        } else if (r.engine == Eff::Network) {
            recommended = r.network->recommended;
            if (r.network->lambda) {
                out.key("lambda"); out.number(r.network->lambda);
            }
        } else if (r.engine == Eff::BruteForce) {
            const Result &b = *r.bruteForce;
            out.key("scoring"); out.string(name(b.scoring.mode));
            out.key("minThrPPercent"); out.number(100.0 * b.minThrP.numerator / b.minThrP.denominator);
            out.key("completion"); out.string(b.completion == Result::Completion::Partial ? "Partial" : "Finished");
            out.key("totalLayouts"); large(out, b.totalLayouts);
            out.key("eligibleLayouts"); large(out, b.eligibleLayouts);
            out.key("queries"); large(out, b.queries);
            out.key("rootDomCalls"); large(out, b.rootDomCalls);
            recommended = b.recommended;
        }
        out.key("recommended"); out.array();
        if (recommended >= 0) out.integer(recommended);
        out.end();
        out.key("moves"); out.array();
        if (r.engine == Eff::MoveProof || r.engine == Eff::JavaSafeEff || r.engine == Eff::WinRate) {
            thrp::Move move;
            r.recommendation(move);
            out.object();
            out.key("move"); writeMove(out, move);
            out.end();
        } else if (r.engine == Eff::Network) {
            for (int i = 0; i < r.network->moves.size; ++i) {
                const thrp::Network::Result::Score &m = r.network->moves[i];
                out.object();
                out.key("move"); writeMove(out, m.move);
                out.key("score"); out.number(m.score);
                out.key("safe"); out.boolean(m.safe);
                out.end();
            }
        } else if (r.engine == Eff::BruteForce) {
            const Result &b = *r.bruteForce;
            for (int i = 0; i < b.moves.size; ++i) {
                const Result::Move &m = b.moves[i];
                out.object();
                out.key("move"); writeMove(out, m.move);
                out.key("score"); out.number((double)m.score);
                out.key("completed"); out.integer(m.completed);
                out.key("won"); out.integer(m.won);
                out.key("reachedUpperBound"); out.boolean(m.reachedUpperBound);
                if (detail && i != (*detail < 0 ? recommended : *detail)) {
                    out.end();
                    continue;
                }
                out.key("distribution"); out.array();
                for (const Result::Distribution &d : b.distributions.span(m.distribution)) {
                    out.object();
                    out.key("ratio"); out.object();
                    out.key("numerator"); out.integer(d.ratio.numerator);
                    out.key("denominator"); out.integer(d.ratio.denominator);
                    out.end();
                    out.key("discarded"); out.integer(d.discarded);
                    out.key("unsearched"); out.integer(d.unsearched);
                    out.key("won"); out.array();
                    for (int n : b.winsByExtraClicks.span(d.won)) out.integer(n);
                    out.end();
                    out.end();
                }
                out.end();
                out.end();
            }
        }
        out.end();
        out.end();
    }

    bool search(bool win, const std::string &op, JsonWriter &out, Error &error) {
        const int source = field("play");
        const bool playing = source >= 0 && input.value(source) == "true";
        if (playing ? !game || game->state() != Game::State::Running : !draft.board.rows) {
            error = Error::InvalidState;
            return false;
        }
        Analysis &a = playing ? playSearch : draft;
        if (op == "start") {
            if (playing) set(a, visible(*game));
            if (!check(a)) {
                error = Error::InvalidState;
                return false;
            }
            if (!targets(a, win)) return false;
            if (win) {
                WinRate::Config cfg;
                if (!winConfig(field("config"), cfg)) return false;
                a.anytime.clear();
                start(a, a.win, playing);
                WinRate().start(*a.win.position, a.win.pool, cfg, requested, a.anytime, a.winResult);
                a.hasWin = true;
            } else {
                ThrP::Config cfg;
                if (!thrConfig(field("config"), a.board.rows, a.board.cols, a.board.mines, cfg)) return false;
                a.exact.clear();
                start(a, a.thr, playing);
                if (cfg.fallback() == ThrP::Config::Fallback::Network) ThrP().start(*a.thr.position, a.thr.pool, cfg, *model, requested, a.exact, a.thrResult);
                else ThrP().start(*a.thr.position, a.thr.pool, cfg, requested, a.exact, a.thrResult);
                a.hasThr = true;
            }
        } else if (!(win ? a.hasWin : a.hasThr)) {
            error = Error::NoTask;
            return false;
        } else if (op == "advance") {
            if (win) {
                long long nodes = 0;
                if (!budget(field("nodeBudget"), nodes)) return false;
                while (nodes && a.anytime.searching() && running()) {
                    const long long batch = std::min(nodes, 4096LL);
                    WinRate().advance(*a.win.position, a.win.pool, batch, a.anytime, a.winResult);
                    nodes -= batch;
                    if (task && nodes && a.anytime.searching()) respond(a, true);
                }
            } else {
                unsigned long long queries = 0;
                if (!count(field("queryBudget"), queries)) return false;
                // 沿用内核的取消检查点，只在收到前端请求时复制已发布的结果。
                auto poll = [&] {
                    if (!running()) return false;
                    if (task) respond(a, false);
                    return true;
                };
                Cancellation sampling(poll);
                if (queries && a.exact.searching()) ThrP().advance(queries, a.exact, a.thrResult);
            }
        } else if (op == "stop") {
            if (win) {
                a.anytime.clear();
                a.win.reset();
                a.hasWin = false;
            } else {
                a.exact.clear();
                a.thr.reset();
                a.hasThr = false;
            }
        } else {
            error = Error::UnknownEndpoint;
            return false;
        }
        if (win) writeWin(a, out, nullptr);
        else writeThr(a, out, nullptr);
        return true;
    }

    bool loadReplay(const PlayState &s, JsonWriter &out) {
        return loadReplay(s, out, {});
    }
    bool loadReplay(const PlayState &s, JsonWriter &out, const vector<int> &ends) {
        std::unique_ptr<Game> trial(create(s));
        trial->enableUndo();
        int hit = -1;
        for (int i = 0; i < s.actions.size; ++i)
            if (!apply(*trial, s.actions[i], hit)) return false;
        review.stream = s;
        review.frames.clear();
        review.scored = review.viewing = 0;
        review.cursor = (int)s.actions.size;
        review.browsing.reset(create(s));
        review.browsing->enableUndo();
        review.scoring = std::move(trial);
        trial.reset(create(s));
        Review::Frame frame;
        int first = 0;
        while (Review().next(*trial, s.actions, first, frame)) {
            review.frames.push_back(frame);
            frame.move.apply(*trial);
            first = frame.decision + 1;
        }
        out.object();
        if (ends.size) {
            out.key("ends"); out.array();
            for (int i = 0; i < ends.size; ++i) out.integer(ends[i]);
            out.end();
        }
        out.key("generated"); out.boolean(review.browsing->generated());
        out.key("length"); out.integer(review.frames.size);
        out.key("rows"); out.integer(s.rows);
        out.key("cols"); out.integer(s.cols);
        out.key("mines"); out.integer(s.mines);
        out.end();
        return true;
    }
    bool importReplay(JsonWriter &out) {
        PlayState s{};
        if (!spec(0, s.rows, s.cols, s.mines) || s.mines == s.rows * s.cols) return false;
        const int source = field("source"), actions = field("actions");
        if (actions < 0 || input[actions].kind != Json::Array) return false;
        const int size = s.rows * s.cols;
        if (!layout(field(source, "layout"), s.rows, s.cols, s.mines, s.layout)) return false;
        // 旧回放的自动开格只记录整批结果。沿用 Play 的逐格动作展开，保留原始帧边界。
        const bool legacy = field("legacy") >= 0;
        std::unique_ptr<Game> trial;
        vector<int> ends;
        int hit = -1, decisions = 0;
        if (legacy) trial.reset(create(s));
        for (int i = actions + 1; i < input[actions].end; i = input[i].end) {
            const std::string kind = text(field(i, "kind"));
            if (legacy && kind == "playUntilNoSafe") {
                automatic(*trial, [&](int cell) {
                    Review::Action a{Kind::Open, cell};
                    if (apply(*trial, a, hit)) {
                        s.actions.push_back(a);
                        ++decisions;
                    }
                });
            } else if (!legacy || kind != "idle") {
                Review::Action a{};
                if (!action(i, size, a) || (legacy && !apply(*trial, a, hit))) return false;
                s.actions.push_back(a);
                if (a.kind == Kind::Open || a.kind == Kind::Chord) ++decisions;
            }
            if (legacy && kind != "flag" && kind != "unflag") ends.push_back(decisions);
        }
        if (legacy) s.cursor = (int)s.actions.size;
        else if (!number(field("cursor"), s.cursor) || s.cursor > s.actions.size) return false;
        return loadReplay(s, out, ends);
    }
    void seekReplay(Game &g, int &cursor, int end) {
        int hit = -1;
        while (cursor > end) {
            g.undo();
            --cursor;
        }
        while (cursor < end) apply(g, review.stream.actions[cursor++], hit);
    }
    bool browse(const std::string &path, JsonWriter &out) {
        int index = 0;
        if (!number(field("index"), index) || index > review.frames.size) return false;
        Game &g = *review.browsing;
        const int end = index == review.frames.size ? (int)review.stream.actions.size : review.frames[index].first;
        if (path.ends_with("/play")) {
            if (index == review.frames.size) return false;
            begin(review.stream, end);
            play.actions.resize(end);
            writePlay(out);
            return true;
        }
        seekReplay(g, review.viewing, end);
        if (path.ends_with("/analysis")) {
            set(draft, visible(g));
            writeBoard(out, draft.board);
        } else {
            out.object();
            out.key("board"); writeBoard(out, visible(g));
            out.key("clicks"); out.integer(g.clicks());
            if (index < review.frames.size) {
                out.key("move"); writeMove(out, review.frames[index].move);
            }
            out.end();
        }
        return true;
    }
    template <class Result>
    void rating(JsonWriter &out, const Result &r) const {
        const char *grades[] = {"Opening", "Great", "Best", "Good", "Inaccurate", "Mistake", "Blunder", "Unknown"};
        out.key("engine"); out.string(name(r.engine));
        out.key("grade"); out.string(grades[(int)r.grade]);
        if (r.hasLoss) {
            out.key("loss");
            if (std::isinf(r.loss)) out.string("∞");
            else out.number(r.loss);
        }
        out.key("candidates"); out.array();
        for (int i = 0; i < r.candidates.size; ++i) {
            const Review::Candidate &c = r.candidates[i];
            out.object();
            out.key("move"); writeMove(out, c.move);
            if (c.hasScore) {
                out.key("score"); out.number(c.score);
            }
            out.end();
        }
        out.end();
    }
    bool next(JsonWriter &out) {
        const std::string mode = text(field("mode"));
        const PlayState &s = review.stream;
        ThrP::Config thr;
        WinRate::Config win;
        if (mode == "Efficiency") {
            if (!thrConfig(field("config"), s.rows, s.cols, s.mines, thr)) return false;
        } else if (mode != "WinRate" || !winConfig(field("config"), win)) return false;
        Game &g = *review.scoring;
        const bool more = review.scored < review.frames.size;
        out.object();
        out.key("done"); out.boolean(!more);
        if (more) {
            const int index = mode == "Efficiency" ? (int)review.frames.size - 1 - review.scored : review.scored;
            const Review::Frame &frame = review.frames[index];
            seekReplay(g, review.cursor, frame.first);
            out.key("board"); writeBoard(out, visible(g));
            out.key("clicks"); out.integer(g.clicks());
            out.key("first"); out.integer(frame.first);
            out.key("decision"); out.integer(frame.decision);
            out.key("move"); writeMove(out, frame.move);
            if (mode == "Efficiency") {
                Review::EfficiencyResult r;
                if (thr.fallback() == ThrP::Config::Fallback::Network) Review().analyze(g, frame.move, thr, *model, r);
                else Review().analyze(g, frame.move, thr, r);
                rating(out, r);
                if (r.outOfRange) {
                    out.key("outOfRange"); out.boolean(true);
                }
                if (r.lambda) {
                    out.key("lambda"); out.number(r.lambda);
                }
                if (r.engine == Eff::BruteForce) {
                    out.key("scoring"); out.string(name(r.scoring.mode));
                }
                out.key("proved"); out.boolean(r.proved);
                using Island = Review::EfficiencyResult::Island;
                const Island &island = r.island;
                const char *kinds[] = {"None", "Inside", "Skipped"};
                out.key("island"); out.object();
                out.key("kind"); out.string(kinds[(int)island.kind]);
                if (island.kind != Island::Kind::None) {
                    out.key("before"); out.integer(island.before);
                }
                if (island.kind == Island::Kind::Inside) {
                    out.key("spent"); out.integer(island.spent);
                    out.key("after"); out.integer(island.after);
                }
                out.end();
            } else {
                Review::WinRateResult r;
                Review().analyze(g, frame.move, win, r);
                rating(out, r);
                out.key("hasSafe"); out.boolean(r.hasSafe);
                out.key("playedSafe"); out.boolean(r.playedSafe);
            }
            if (!running()) return false;
            seekReplay(g, review.cursor, frame.decision + 1);
            out.key("endClicks"); out.integer(g.clicks());
            ++review.scored;
        }
        out.end();
        return true;
    }

    bool find(const std::string &op, JsonWriter &out, Error &error) {
        using Status = Finder::Status;
        Finder &f = finder;
        thrp::EffBoardGen::Result &r = f.result;
        if (op == "start") {
            int rows = 0, cols = 0, mines = 0, threads = 1;
            U128 initial;
            thrp::EffBoardGen::Config cfg{};
            if (!spec(0, rows, cols, mines) || mines == rows * cols || !seed(field("seed"), initial) ||
                !ratio(field("target"), cfg.target) || !cfg.target.numerator || !number(field("extraClicks"), cfg.extraClicks)) return false;
            if (field("threads") >= 0) {
                if (!number(field("threads"), threads) || !threads) return false;
            }
#ifdef __EMSCRIPTEN__
            threads = 1;
#else
            threads = std::min(threads, (int)std::max(1u, std::thread::hardware_concurrency()));
#endif
            f.rows = rows;
            f.cols = cols;
            f.mines = mines;
            f.threads = threads;
            f.config = cfg;
            r.nextSeed = initial;
            r.attempts = r.domCalls = 0;
            f.status = Status::Searching;
        } else if (f.status == Status::Idle) {
            error = Error::NoTask;
            return false;
        } else if (op == "advance") {
            int attempts = 0;
            if (f.status != Status::Searching) return false;
            if (field("attemptBudget") >= 0) {
                if (!number(field("attemptBudget"), attempts) || !attempts) return false;
            } else if (!task) return false;
            const long long old = r.attempts, dom = r.domCalls;
            // find 首次检查取消时就可能收到进度请求，不能把上一批计入两次。
            r.attempts = r.domCalls = 0;
#ifndef __EMSCRIPTEN__
            const int workers = attempts ? std::min(f.threads, attempts) : f.threads;
            if (workers > 1) {
                Random seeder(r.nextSeed.lo, r.nextSeed.hi);
                std::vector<U128> seeds((std::size_t)workers);
                for (int i = 0; i < workers; ++i) seeds[(std::size_t)i] = {seeder.next(), seeder.next()};
                r.nextSeed = {seeder.next(), seeder.next()};

                std::vector<thrp::EffBoardGen::Result> results((std::size_t)workers);
                std::atomic<bool> done{false};
                std::atomic<int> winner{-1};
                std::atomic<long long> batchAttempts{0}, batchDomCalls{0};

                auto runWorker = [&](int id) {
                    const long long quota = attempts ? (attempts / workers + (id < attempts % workers ? 1 : 0)) : 0;
                    long long syncedAtt = 0, syncedDom = 0;
                    thrp::EffBoardGen::Result &local = results[(std::size_t)id];
                    const bool hit = thrp::EffBoardGen().find(f.rows, f.cols, f.mines, seeds[(std::size_t)id], f.config, local,
                        [&](const thrp::EffBoardGen::Progress &p) {
                            if (!(p.attempts & 1023)) {
                                const long long dAtt = p.attempts - syncedAtt, dDom = p.domCalls - syncedDom;
                                const long long totAtt = batchAttempts.fetch_add(dAtt, std::memory_order_relaxed) + dAtt;
                                const long long totDom = batchDomCalls.fetch_add(dDom, std::memory_order_relaxed) + dDom;
                                syncedAtt = p.attempts;
                                syncedDom = p.domCalls;
                                if (id == 0) progress(old + totAtt, dom + totDom);
                            }
                            return !quota || p.attempts < quota;
                        }, [&] {
                            return !done.load(std::memory_order_relaxed) && running();
                        });
                    batchAttempts.fetch_add(local.attempts - syncedAtt, std::memory_order_relaxed);
                    batchDomCalls.fetch_add(local.domCalls - syncedDom, std::memory_order_relaxed);
                    if (hit) {
                        int expected = -1;
                        winner.compare_exchange_strong(expected, id, std::memory_order_acq_rel);
                        done.store(true, std::memory_order_relaxed);
                    }
                };

                std::vector<std::thread> pool;
                pool.reserve((std::size_t)(workers - 1));
                for (int i = 1; i < workers; ++i) pool.emplace_back(runWorker, i);
                runWorker(0);
                for (std::thread &t : pool) t.join();

                const long long totalAtt = old + batchAttempts.load(std::memory_order_relaxed);
                const long long totalDom = dom + batchDomCalls.load(std::memory_order_relaxed);
                const int won = winner.load(std::memory_order_acquire);
                if (won >= 0) {
                    thrp::EffBoardGen::Result &best = results[(std::size_t)won];
                    r.found = true;
                    r.mines.swap(best.mines);
                    r.opening.swap(best.opening);
                    r.seed = best.seed;
                    r.threeBV = best.threeBV;
                    r.dom = best.dom;
                    f.status = Status::Found;
                }
                r.attempts = totalAtt;
                r.domCalls = totalDom;
                progress(totalAtt, totalDom);
            } else
#endif
            {
                const bool found = thrp::EffBoardGen().find(f.rows, f.cols, f.mines, r.nextSeed, f.config, r,
                    [&](const thrp::EffBoardGen::Progress &p) {
#ifndef __EMSCRIPTEN__
                        if (!(p.attempts & 1023)) progress(old + p.attempts, dom + p.domCalls);
#endif
                        return !attempts || p.attempts < attempts;
                    }, [&] {
#ifdef __EMSCRIPTEN__
                        return finding(old + r.attempts, dom + r.domCalls);
#else
                        return running();
#endif
                    });
                r.attempts += old;
                r.domCalls += dom;
                if (found) f.status = Status::Found;
            }
        } else if (op == "stop") {
            if (f.status == Status::Searching) f.status = Status::Stopped;
        } else if (op == "accept") {
            if (f.status != Status::Found) {
                error = Error::InvalidState;
                return false;
            }
            begin({f.rows, f.cols, f.mines, r.mines, {}, 0}, 0);
            opening = r.opening;
            writePlay(out);
            return true;
        } else if (op != "progress") {
            error = Error::UnknownEndpoint;
            return false;
        }
        out.object();
        out.key("status"); out.string(f.status == Status::Found ? "Found" : f.status == Status::Searching ? "Searching" : "Stopped");
        out.key("attempts"); large(out, r.attempts);
        out.key("domCalls"); large(out, r.domCalls);
        if (f.status == Status::Found) {
            out.key("board"); writeLayout(out, r.mines, f.mines);
            out.key("threeBV"); out.integer(r.threeBV);
            out.key("dom");
            if (r.dom < 0) out.null();
            else out.integer(r.dom);
            out.key("opening"); out.array();
            for (int i = 0; i < r.opening.size; ++i) out.integer(r.opening[i]);
            out.end();
        }
        out.end();
        return true;
    }
    bool inspect(JsonWriter &out) {
        const int board = field("board"), show = field("showDom"), limit = field("budget");
        EditorState b{};
        long long max = -1;
        if (!spec(board, b.rows, b.cols, b.mines) || show < 0 || input[show].kind != Json::Boolean ||
            (limit >= 0 && (!input.integer(limit, max) || max < -1 || max > (std::numeric_limits<int>::max)())) ||
            !layout(field(board, "layout"), b.rows, b.cols, b.mines, b.layout)) return false;
        editor = b;
        Game g(b.layout);
        std::string numbers;
        for (int i = 0; i < b.rows * b.cols; ++i) numbers += (char)('0' + g.number(i % b.cols, i / b.cols));
        out.object();
        out.key("numbers"); out.string(numbers);
        out.key("threeBV"); out.integer(thrp::ThreeBV().threeBV(b.layout));
        if (input.value(show) == "true") {
            const int clicks = thrp::Dom().plan(b.layout, (int)max, moves);
            out.key("clicks"); out.integer(clicks);
            out.key("moves"); out.array();
            for (int i = 0; i < moves.size; ++i) writeMove(out, moves[i]);
            out.end();
        }
        out.end();
        return true;
    }

    bool share(bool encode, JsonWriter &out, Error &error) {
        Codec codec;
        out.object();
        if (encode) {
            const std::string mode = text(field("mode"));
            std::string url;
            if (mode == "Reviewer" && review.scoring) url = codec.encode(review.stream);
            else if (mode == "Play" && game) url = codec.encode(play);
            else if (mode == "Analysis" && draft.board.rows) url = codec.encode(draft.board);
            else if (mode == "Editor" && editor.rows) url = codec.encode(editor);
            if (url.empty()) {
                error = Error::InvalidState;
                return false;
            }
            out.key("fragment"); out.string(url);
        } else {
            error = Error::InvalidFragment;
            const std::string url = text(field("fragment"));
            out.key("mode");
            if (url.starts_with("#p")) {
                PlayState s{};
                if (!codec.decode(url, s)) return false;
                begin(s, s.cursor);
                out.string("Play");
                out.key("state"); writePlay(out);
            } else if (url.starts_with("#a")) {
                AnalysisState b{};
                if (!codec.decode(url, b)) return false;
                set(draft, b);
                out.string("Analysis");
                out.key("state"); writeBoard(out, b);
            } else {
                EditorState b{};
                if (!codec.decode(url, b)) return false;
                editor = b;
                out.string("Editor");
                out.key("state"); writeLayout(out, b.layout, b.mines);
            }
        }
        out.end();
        return true;
    }
    bool route(const std::string &path, JsonWriter &out, Error &error) {
        if (path == "/api/url/encode" || path == "/api/url/decode") return share(path.ends_with("encode"), out, error);
        if (path == "/api/session/info") {
            out.object();
            out.key("version"); out.string("0.18");
            out.key("buildTime"); out.string(__DATE__ " " __TIME__);
            out.key("templateCount"); out.integer(winrate::TemplateData().count());
            out.key("maxThreads");
#ifdef __EMSCRIPTEN__
            out.integer(1);
#else
            out.integer(std::max(1u, std::thread::hardware_concurrency()));
#endif
            out.key("modelLoaded"); out.boolean(model != nullptr);
            out.key("conditional"); out.boolean(model && model->conditional());
            out.key("modelRows"); out.integer(model ? model->rows() : 0);
            out.key("modelCols"); out.integer(model ? model->cols() : 0);
            out.end();
            return true;
        }
        const int request = field("probability");
        if (request >= 0 && input[request].kind != Json::Boolean) return false;
        if (path.starts_with("/api/play/eff/")) return find(path.substr(14), out, error);
        if (path == "/api/play/new") {
            PlayState s{};
            if (!spec(0, s.rows, s.cols, s.mines) || s.mines == s.rows * s.cols) return false;
            begin(s, s.cursor);
            writePlay(out);
            return true;
        }
        if (path.starts_with("/api/play/")) {
            if (!game) {
                error = Error::InvalidState;
                return false;
            }
            if (path == "/api/play/probability") {
                if (game->state() != Game::State::Running) {
                    error = Error::InvalidState;
                    return false;
                }
                if (playProbability(out)) return true;
                error = Error::BudgetExceeded;
                return false;
            }
            if (path == "/api/play/result") {
                if (game->state() == Game::State::Running) {
                    error = Error::InvalidState;
                    return false;
                }
                out.object();
                out.key("zini"); out.integer(std::min(play.rows, play.cols) <= 16 ? thrp::Dom().minimum(game->mines()) : -1);
                out.end();
                return true;
            }
            if (path == "/api/play/action") {
                if (text(field("kind")) == "playUntilNoSafe")
                    automatic(*game, [&](int cell) { record({Kind::Open, cell}); });
                else {
                    Review::Action a{};
                    if (!action(0, play.rows * play.cols, a)) return false;
                    if (!record(a)) {
                        error = Error::IllegalAction;
                        return false;
                    }
                }
                writePlay(out);
                return true;
            }
            if (path == "/api/play/seek") {
                int cursor = 0;
                if (!number(field("cursor"), cursor) || cursor > play.actions.size) return false;
                seek(cursor);
                writePlay(out);
                return true;
            }
            if (path == "/api/play/analysis") {
                set(draft, visible(*game));
                writeBoard(out, draft.board);
                return true;
            }
            if (path == "/api/play/editor") {
                if (game->generated()) editor = {play.rows, play.cols, play.mines, game->mines()};
                else {
                    const U128 seed = randomSeed();
                    Random random(seed.lo, seed.hi);
                    editor = {play.rows, play.cols, play.mines, Grid<char>(play.rows, play.cols, 0)};
                    Minefield().generate(editor.layout, play.mines, random);
                }
                writeLayout(out, editor.layout, editor.mines);
                return true;
            }
            if (path == "/api/play/reviewer" && game->state() != Game::State::Running) return loadReplay(play, out);
            if (path == "/api/play/reviewer") {
                error = Error::InvalidState;
                return false;
            }
        }
        if (path == "/api/editor/inspect") return inspect(out);
        if (path == "/api/editor/play") {
            const int size = editor.rows * editor.cols;
            if (size == editor.mines) {
                error = Error::InvalidState;
                return false;
            }
            begin({editor.rows, editor.cols, editor.mines, editor.layout, {}, 0}, 0);
            writePlay(out);
            return true;
        }
        if (path.starts_with("/api/analysis/")) {
            if (path.starts_with("/api/analysis/winrate/")) return search(true, path.substr(22), out, error);
            if (path.starts_with("/api/analysis/thrp/")) return search(false, path.substr(19), out, error);
            if (!draft.board.rows && path != "/api/analysis/set") {
                error = Error::InvalidState;
                return false;
            }
            if (path == "/api/analysis/set" || path == "/api/analysis/edit") {
                if (!edit(path.ends_with("set"))) return false;
                writeBoard(out, draft.board);
                return true;
            }
            if (path == "/api/analysis/probability" || path == "/api/analysis/cell") return probabilities(path.ends_with("cell"), out, error);
        }
        if (path == "/api/reviewer/load") {
            if (field("fragment") < 0) return importReplay(out);
            PlayState s{};
            return Codec().decode(text(field("fragment")), s) && loadReplay(s, out);
        }
        if (path.starts_with("/api/reviewer/")) {
            if (!review.scoring) {
                error = Error::InvalidState;
                return false;
            }
            if (path == "/api/reviewer/next") return next(out);
            if (path == "/api/reviewer/editor") {
                if (!review.browsing->generated()) {
                    error = Error::InvalidState;
                    return false;
                }
                writeLayout(out, review.browsing->mines(), review.stream.mines);
                return true;
            }
            if (path == "/api/reviewer/frame" || path == "/api/reviewer/analysis" || path == "/api/reviewer/play")
                return browse(path, out);
        }
        error = Error::UnknownEndpoint;
        return false;
    }
};

Session::Session() : state(new State()) {}
Session::~Session() { delete state; }

bool Session::loadModel(span<const unsigned char> bytes) {
    std::unique_ptr<thrp::Network::Model> model(new thrp::Network::Model(16, 16));
    if (!model->loadBundle(bytes)) return false;
    state->model.swap(model);
    return true;
}

void Session::stop(int task) {
#ifndef __EMSCRIPTEN__
    state->stopped.store(task);
#else
    (void)task;
#endif
}

std::string Session::progress(int task, int detail) const {
#ifndef __EMSCRIPTEN__
    const int active = state->active.load();
    if (active == task) {
        const std::shared_ptr<const std::string> snapshot = state->snapshot.exchange(nullptr);
        state->snapshotDetail.store(detail, std::memory_order_relaxed);
        state->snapshotTask.store(task, std::memory_order_release);
        if (snapshot && state->active.load() == task) return *snapshot;
    } else if (active == -task) {
        JsonWriter out;
        out.object();
        out.key("attempts"); state->large(out, state->attempts.load(std::memory_order_relaxed));
        out.key("domCalls"); state->large(out, state->domCalls.load(std::memory_order_relaxed));
        out.end();
        return out.text();
    }
#else
    (void)task;
    (void)detail;
#endif
    return "null";
}

std::string Session::handle(const std::string &path, const std::string &jsonBody) {
    Error error = Error::InvalidRequest;
    if (!parseJson(jsonBody, state->input)) error = Error::InvalidJson;
    else if (state->input[0].kind == JsonValue::Kind::Object) {
        JsonWriter result;
        result.object();
        result.key("ok"); result.boolean(true);
        result.key("data");
        state->task = 0;
        state->number(state->field("task"), state->task);
#ifndef __EMSCRIPTEN__
        state->active.store(0);
        state->snapshot.store(nullptr);
        state->progress(0, 0);
        state->snapshotTask.store(0);
        // 负号区分找盘计数与搜索快照。
        state->active.store(path == "/api/play/eff/advance" ? -state->task : state->task);
#endif
        auto keepRunning = [&] { return state->running(); };
        Cancellation task(keepRunning);
        const bool ok = state->route(path, result, error);
#ifndef __EMSCRIPTEN__
        state->active.store(0);
#endif
        if ((task.cancelled() || !state->running()) && !path.ends_with("/advance") &&
            !(ok && path == "/api/reviewer/next"))
            return R"({"ok":true,"data":{"cancelled":true}})";
        if (ok) {
            result.end();
            return result.text();
        }
    }
    const char *names[] = {"InvalidJson", "InvalidRequest", "UnknownEndpoint", "InvalidState", "IllegalAction",
                           "InvalidFragment", "NoTask", "BudgetExceeded"};
    JsonWriter failure;
    failure.object();
    failure.key("ok"); failure.boolean(false);
    failure.key("error"); failure.string(names[(int)error]);
    failure.end();
    return failure.text();
}

} // 命名空间 mss::ui
