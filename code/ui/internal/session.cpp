#include "ui/internal/session.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <random>
#include <thread>
#include <type_traits>

#include "algo/zini_engine/base/three_bv.h"
#include "algo/zini_engine/dom/dom_solver.h"
#include "core/algorithm/rng.h"
#include "core/cancellation.h"
#include "ui/internal/json.h"

namespace mss::ui {

struct Session::Endpoints {
    struct Route {
        std::string_view path;
        TaskManager::Policy policy;
        bool (Endpoints::*prepare)();
    };

    const Route *lookup(std::string_view path) const {
        using enum TaskManager::Lane;
        using enum TaskManager::Effect;
        // 路径、车道、对旧任务的影响、能否停止、替换组、参数解析入口。
        static constexpr Route routes[] = {
            {"/api/session/info",               {ConstTime, Refresh, false, 0}, &Endpoints::refresh},
            {"/api/play/new",                   {ConstTime, Write,   false, 0}, &Endpoints::newGame},
            {"/api/play/action",                {ConstTime, Write,   false, 0}, &Endpoints::playAction},
            {"/api/play/seek",                  {ConstTime, Write,   true,  1}, &Endpoints::seek},
            {"/api/play/probability",           {ConstTime, Read,    true,  2}, &Endpoints::playProbability},
            {"/api/play/result",                {ConstTime, Write,   true,  0}, &Endpoints::result},
            {"/api/play/analysis",              {ConstTime, Write,   false, 0}, &Endpoints::toAnalysis},
            {"/api/play/editor",                {ConstTime, Write,   false, 0}, &Endpoints::toEditor},
            {"/api/play/reviewer",              {ConstTime, Write,   false, 0}, &Endpoints::toReview},
            {"/api/editor/inspect",             {ConstTime, Write,   true,  3}, &Endpoints::inspect},
            {"/api/editor/play",                {ConstTime, Write,   false, 0}, &Endpoints::editorPlay},
            {"/api/analysis/set",               {ConstTime, Write,   false, 0}, &Endpoints::setBoard},
            {"/api/analysis/edit",              {ConstTime, Write,   false, 0}, &Endpoints::editBoard},
            {"/api/analysis/cell",              {ConstTime, Read,    true,  4}, &Endpoints::cell},
            {"/api/analysis/probability",       {ConstTime, Read,    true,  5}, &Endpoints::analysisProbability},
            {"/api/analysis/winrate/start",     {ConstTime, Write,   true,  0}, &Endpoints::start<true>},
            {"/api/analysis/winrate/advance",   {Anytime,   Write,   true,  0}, &Endpoints::advance<true>},
            {"/api/analysis/winrate/stop",      {ConstTime, Write,   false, 0}, &Endpoints::stop<true>},
            {"/api/analysis/thrp/start",        {ConstTime, Write,   true,  0}, &Endpoints::start<false>},
            {"/api/analysis/thrp/advance",      {Anytime,   Write,   true,  0}, &Endpoints::advance<false>},
            {"/api/analysis/thrp/stop",         {ConstTime, Write,   false, 0}, &Endpoints::stop<false>},
            {"/api/play/eff/start",             {ConstTime, Write,   false, 0}, &Endpoints::findStart},
            {"/api/play/eff/advance",           {Anytime,   Write,   true,  0}, &Endpoints::find},
            {"/api/play/eff/stop",              {ConstTime, Write,   false, 0}, &Endpoints::findStop},
            {"/api/play/eff/accept",            {ConstTime, Write,   false, 0}, &Endpoints::accept},
            {"/api/reviewer/load",              {ConstTime, Write,   false, 0}, &Endpoints::load},
            {"/api/reviewer/frame",             {ConstTime, Read,    false, 0}, &Endpoints::browse<Mode::Reviewer>},
            {"/api/reviewer/next",              {Anytime,   Write,   true,  0}, &Endpoints::next},
            {"/api/reviewer/analysis",          {ConstTime, Write,   false, 0}, &Endpoints::browse<Mode::Analysis>},
            {"/api/reviewer/play",              {ConstTime, Write,   false, 0}, &Endpoints::browse<Mode::Play>},
            {"/api/reviewer/editor",            {ConstTime, Write,   false, 0}, &Endpoints::reviewEditor},
            {"/api/url/encode",                 {ConstTime, Read,    false, 0}, &Endpoints::encode},
            {"/api/url/decode",                 {ConstTime, Write,   false, 0}, &Endpoints::decode},
        };
        for (const Route &entry : routes)
            if (entry.path == path) return &entry;
        return nullptr;
    }

    enum class Mode { Play, Analysis, Editor, Reviewer };
    struct Edit {
        struct Change { int cell; char value; };
        vector<Change> changes;
        vector<int> flags, candidates;
        bool setFlags, setCandidates, setOpens;
        int opens;
    };
    struct Config {
        WinRate::Config win;
        ThrP::Config::Fallback fallback;
        optional<thrp::BruteForce::Config> exact;
        bool hasWinRate;
    };

    Session &session;
    JsonValue input;
    Send send;
    long long taskId;
    int detail;
    bool probability, progress;
    const Route *route;

    Endpoints(Session &owner) : session(owner), taskId(0), detail(-1), probability(false), progress(false), route(nullptr) {}

    template <class Work> bool submit(const Work &work);
    template <class Work> bool submit(const Work &work, const std::function<void()> &onCancel);
    template <class Work, class Snapshot> bool advanceTask(const Work &work, const Snapshot &snapshot);
    bool refresh();
    bool newGame();
    bool playAction();
    bool seek();
    bool playProbability();
    bool result();
    bool toAnalysis();
    bool toEditor();
    bool toReview();
    bool inspect();
    bool editorPlay();
    bool setBoard();
    bool editBoard();
    bool cell();
    bool analysisProbability();
    template <bool Win> bool start();
    template <bool Win> bool advance();
    template <bool Win> bool stop();
    bool findStart();
    bool find();
    bool findStop();
    bool accept();
    bool load();
    template <Mode Target> bool browse();
    bool next();
    bool reviewEditor();
    bool encode();
    bool decode();

    using Json = JsonValue::Kind;
    using Kind = Review::Action::Kind;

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
        if (!count(id, n) || n > (unsigned long long)(std::numeric_limits<long long>::max)()) return false;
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
    bool ratio(int id, zini::Ratio &out) const {
        int n = 0, d = 0;
        if (!number(field(id, "numerator"), n) || !number(field(id, "denominator"), d) || !d) return false;
        out = zini::Ratio(n, d);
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
    bool action(int id, Review::Action &out) const {
        const std::string kind = text(field(id, "kind"));
        if (kind == "open") out.kind = Kind::Open;
        else if (kind == "flag") out.kind = Kind::Flag;
        else if (kind == "unflag") out.kind = Kind::Unflag;
        else if (kind == "chord") out.kind = Kind::Chord;
        else return false;
        return number(field(id, "cell"), out.cell);
    }
    bool winConfig(int id, WinRate::Config &out) const {
        if (id < 0 || input[id].kind != Json::Object) return false;
        const int exact = field(id, "exact"), any = field(id, "anytime");
        if (exact >= 0) {
            winrate::BruteForce::Config &b = out.exact.emplace();
            const std::string mode = text(field(exact, "rootMode"));
            if (mode == "Best") b.rootMode = winrate::BruteForce::Config::RootMode::Best;
            else if (mode == "All") b.rootMode = winrate::BruteForce::Config::RootMode::All;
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
    bool exactConfig(int exact, thrp::BruteForce::Config &b) const {
        const std::string mode = text(field(exact, "scoring"));
        if (mode == "ThrP") b.scoring.mode = zini::Scoring::Config::Mode::ThrpGoal;
        else if (mode == "Eff") b.scoring.mode = zini::Scoring::Config::Mode::ExpScore;
        else if (mode == "Ceff") b.scoring.mode = zini::Scoring::Config::Mode::Ceff;
        else if (mode == "ZiniMatch") b.scoring.mode = zini::Scoring::Config::Mode::ZiniMatch;
        else return false;
        return ratio(field(exact, "minThrP"), b.minThrP) && number(field(exact, "jointLimit"), b.jointLimit) &&
               count(field(exact, "jointMemoryBytes"), b.jointMemoryBytes) && count(field(exact, "queryLimit"), b.queryLimit);
    }

    bool cells(int id, vector<int> &out) const {
        if (id < 0 || input[id].kind != Json::Array) return false;
        for (int i = id + 1; i < input[id].end; i = input[i].end) {
            int cell;
            if (!number(i, cell)) return false;
            out.push_back(cell);
        }
        if (out.size <= 1) return true;
        vector<int> sorted = out;
        std::sort(sorted.data, sorted.data + sorted.size);
        return std::adjacent_find(sorted.data, sorted.data + sorted.size) == sorted.data + sorted.size;
    }

    bool board(Codec::AnalysisState &b) const {
        if (!spec(0, b.rows, b.cols, b.mines)) return false;
        const std::string cells = text(field("cells"));
        if ((int)cells.size() != b.rows * b.cols || cells.find_first_not_of("?012345678MS") != std::string::npos) return false;
        b.cells.resize(b.rows, b.cols, '?');
        std::copy(cells.begin(), cells.end(), b.cells[0]);
        const int size = b.rows * b.cols;
        if (field("candidates") >= 0 && !bits(field("candidates"), size, b.candidates)) return false;
        if (!bits(field("flags"), size, b.flags)) return false;
        if (!number(field("opens"), b.opens)) return false;
        if (b.opens > (std::numeric_limits<int>::max)() - b.flags.popcount()) return false;
        for (int i = 0; i < size; ++i)
            if (b.cells[0][i] >= '0' && b.cells[0][i] <= '8' && b.flags.test(i)) return false;
        return true;
    }

    bool edit(Edit &edit) const {
        const int id = field("changes");
        if (id >= 0) {
            if (input[id].kind != Json::Array) return false;
            for (int i = id + 1; i < input[id].end; i = input[i].end) {
                int cell;
                const std::string value = text(field(i, "value"));
                if (!number(field(i, "cell"), cell) || value.size() != 1 || value.find_first_not_of("?012345678MS") != std::string::npos) return false;
                edit.changes.push_back({cell, value[0]});
            }
        }
        edit.setFlags = field("flags") >= 0;
        edit.setCandidates = field("candidates") >= 0;
        edit.setOpens = field("opens") >= 0;
        return (!edit.setFlags || cells(field("flags"), edit.flags)) &&
               (!edit.setCandidates || cells(field("candidates"), edit.candidates)) &&
               (!edit.setOpens || number(field("opens"), edit.opens));
    }
    bool config(bool efficiency, Config &s) const {
        if (!efficiency) return winConfig(field("config"), s.win);
        using Fallback = ThrP::Config::Fallback;
        const int id = field("config"), exact = field(id, "exact");
        if (exact >= 0 && !exactConfig(exact, s.exact.emplace())) return false;
        const std::string fallback = text(field(id, "fallback"));
        if (fallback == "None") s.fallback = Fallback::None;
        else if (fallback == "Network") s.fallback = Fallback::Network;
        else if (fallback == "JavaSafeEff") s.fallback = Fallback::JavaSafeEff;
        else return false;
        if (s.fallback == Fallback::None) return true;
        const int win = field(id, "winRate");
        s.hasWinRate = win >= 0;
        if (!s.hasWinRate) return s.fallback == Fallback::Network; // 初级盘不使用网络，执行时按盘面判断。
        return winConfig(win, s.win) && (!s.win.anytime.hasValue() || s.win.anytime->recommendationBudget.hasValue());
    }
    bool replay(Codec::PlayState &s) const {
        if (!spec(0, s.rows, s.cols, s.mines) || s.mines == s.rows * s.cols) return false;
        const int source = field("source"), actions = field("actions");
        if (actions < 0 || input[actions].kind != Json::Array) return false;
        const int size = s.rows * s.cols;
        if (!layout(field(source, "layout"), s.rows, s.cols, s.mines, s.layout)) return false;
        for (int i = actions + 1; i < input[actions].end; i = input[i].end) {
            Review::Action a;
            if (!action(i, a) || a.cell >= size) return false;
            s.actions.push_back(a);
        }
        if (!number(field("cursor"), s.cursor) || s.cursor > s.actions.size) return false;
        return true;
    }
    bool playing(bool &value) const {
        const int play = field("play");
        if (play >= 0 && input[play].kind != Json::Boolean) return false;
        value = play >= 0 && input.value(play) == "true";
        return true;
    }
};

struct Session::Writer {
    using Kind = Review::Action::Kind;
    using Win = WinRate::Result::Engine;
    using Eff = ThrP::Result::Engine;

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
    void writeMove(JsonWriter &out, const zini::Move &move) const {
        out.object();
        out.key("kind"); out.string(move.kind == zini::Move::Kind::Open ? "open" : "chord");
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
    void writeBoard(JsonWriter &out, const Codec::AnalysisState &b) const {
        out.object();
        dimensions(out, b.rows, b.cols, b.mines);
        out.key("cells"); out.string(std::string(b.cells[0], b.rows * b.cols));
        out.key("flags"); writeBits(out, b.flags);
        out.key("candidates"); writeBits(out, b.candidates);
        out.key("opens"); out.integer(b.opens);
        out.end();
    }
    void writeProbability(JsonWriter &out, const Position::ProbabilityResult &result, const Position::State &p, const Position::Pool &pool) const {
        const long double totalWays = result.totalWays;
        out.object();
        out.key("totalWays");
        if (totalWays > 9007199254740991.L) {
            // 部分目标的浮点文本转换会先缩为 double。先在原精度内缩放，再按十进制串传递。
            long double ways = totalWays;
            int zeros = 0;
            while (ways >= 1e18L) {
                ways /= 10;
                ++zeros;
            }
            std::string digits = std::to_string((unsigned long long)std::round(ways));
            digits.append(zeros, '0');
            out.string(digits);
        } else out.number((double)totalWays);
        out.key("mineProbability"); out.array();
        for (int i = 0; i < p.board.cells.rows() * p.board.cells.cols(); ++i) {
            if (probability::ObservedBoard().isNumber(p.board.cells[0][i])) out.null();
            else out.number((double)probability::Probability().mineProbability(result.boxes, pool.probabilities, i, p.basic, p.structure));
        }
        out.end();
        out.end();
    }
    const char *name(Win engine) const {
        const char *names[] = {"None", "Safe", "LowRisk", "Anytime", "BruteForce"};
        return names[(int)engine];
    }
    const char *name(Eff engine) const {
        const char *names[] = {"None", "MoveProof", "BruteForce", "JavaSafeEff", "Network", "WinRate"};
        return names[(int)engine];
    }
    const char *name(zini::Scoring::Config::Mode mode) const {
        const char *names[] = {"Eff", "Ceff", "ThrP", "ZiniMatch"};
        return names[(int)mode];
    }
    void writeWin(const SessionData::Analysis &analysis, JsonWriter &out, const int *detail) const {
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
    void writeThr(const SessionData::Analysis &analysis, JsonWriter &out, const int *detail) const {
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
            out.object();
            out.key("move");
            if (r.engine == Eff::MoveProof) writeMove(out, r.moveProof->move);
            else if (r.engine == Eff::JavaSafeEff) writeMove(out, r.javaSafeEff->move);
            else writeMove(out, r.winRate);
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
    template <class Result> void writeRating(JsonWriter &out, const Review::Frame &frame, const Result &r) const {
        out.key("done"); out.boolean(false);
        out.key("first"); out.integer(frame.first);
        out.key("decision"); out.integer(frame.decision);
        out.key("move"); writeMove(out, frame.move);
        if constexpr (std::is_same_v<Result, Review::EfficiencyResult>) {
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
            rating(out, r);
            out.key("hasSafe"); out.boolean(r.hasSafe);
            out.key("playedSafe"); out.boolean(r.playedSafe);
        }
    }

    bool failure(const char *error, const Send &send) const {
        JsonWriter out;
        out.object();
        out.key("ok"); out.boolean(false);
        out.key("error"); out.string(error);
        out.end();
        return send(out.text(), true);
    }
    void cancel(const Send &send) const { send(R"({"ok":true,"data":{"cancelled":true}})", true); }

    template <class Write>
    bool reply(const Send &send, const TaskManager::Selection *choice, bool cancelled, const Write &write) const {
        JsonWriter out;
        out.object();
        if (choice) {
            out.key("revision"); out.integer(choice->revision);
            out.key("progress");
        } else {
            out.key("ok"); out.boolean(true);
            out.key("data");
        }
        write(out);
        if (cancelled) {
            out.key("cancelled"); out.boolean(true);
        }
        out.end();
        return send(out.text(), !choice);
    }

    bool search(const Send &send, const SessionData::Analysis &a, bool win, const TaskManager::Selection *choice, bool cancelled) const {
        return reply(send, choice, cancelled, [&](JsonWriter &out) {
            const int *detail = choice ? &choice->detail : nullptr;
            if (win) writeWin(a, out, detail);
            else writeThr(a, out, detail);
        });
    }

    bool finder(const Send &send, const SessionData::Finder &f, const TaskManager::Selection *choice, bool cancelled) const {
        using Status = SessionData::Finder::Status;
        return reply(send, choice, cancelled, [&](JsonWriter &out) {
            out.object();
            const bool found = f.status == Status::Found;
            if (!choice) {
                out.key("status"); out.string(found ? "Found" : f.status == Status::Searching ? "Searching" : "Stopped");
            }
            out.key("attempts"); large(out, f.progress.attempts);
            out.key("domCalls"); large(out, f.progress.domCalls);
            if (found) {
                const zini::EffBoardResult &r = f.result;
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
        });
    }
};

// 下列操作只从已调度的闭包调用，解析请求的线程不接触对局和搜索池。
struct Session::Execution {
    SessionData &data;
    TaskManager::Context &task;
    const Send &send;
    bool progress, includeProbability;
    Writer writer;

    bool interrupted() {
        if (task.yielding()) return false;
        writer.cancel(send);
        return true;
    }
    bool fail(const char *error) {
        if (!task.fail()) return interrupted();
        writer.failure(error, send);
        return true;
    }
    template <class Write> bool done(const Write &write) {
        if (!task.commit()) return interrupted();
        writer.reply(send, nullptr, false, write);
        return true;
    }
    template <class Write> bool object(const Write &write) {
        return done([&](JsonWriter &out) {
            out.object();
            write(out);
            out.end();
        });
    }
    bool board() {
        return done([&](JsonWriter &out) { writer.writeBoard(out, data.draft.board); });
    }
    bool layout(const Grid<char> &grid, int mines) {
        return done([&](JsonWriter &out) { writer.writeLayout(out, grid, mines); });
    }

    int threads() const {
#ifdef __EMSCRIPTEN__
        return 1;
#else
        return (int)std::max(1u, std::thread::hardware_concurrency());
#endif
    }

    U128 randomSeed() const {
        std::random_device random;
        return {((unsigned long long)random() << 32) | random(), ((unsigned long long)random() << 32) | random()};
    }
    Codec::AnalysisState visible(const Game &source) const {
        const Position::State &p = source.position();
        const int rows = p.board.cells.rows(), cols = p.board.cells.cols();
        Codec::AnalysisState b{rows, cols, p.board.totalMines, Grid<char>(rows, cols, '?'), p.flags, p.opens, {}};
        for (int i = 0; i < rows * cols; ++i) b.cells[0][i] = "012345678?MS"[(int)p.board.cells[0][i]];
        return b;
    }
    bool apply(Game &g, Review::Action a, int &hit) {
        if (g.state() != Game::State::Running) return false;
        if (a.kind == Review::Action::Kind::Flag) return g.flag(a.cell);
        if (a.kind == Review::Action::Kind::Unflag) return g.unflag(a.cell);
        const probability::ObservedBoard::Result &board = g.position().board;
        if (a.kind == Review::Action::Kind::Open) {
            if (g.flags().test(a.cell) || probability::ObservedBoard().isNumber(board.cells[0][a.cell])) return false;
            const auto [row, col] = board.pos(a.cell);
            if (g.play(col, row) == 9) hit = a.cell;
            return true;
        }
        if (!g.chord(a.cell)) return false;
        if (g.state() == Game::State::Lost) {
            data.neighbors.reset(board.cells.rows(), board.cells.cols());
            for (int n : data.neighbors.adjacent(a.cell))
                if (!g.flags().test(n) && g.mines()[0][n]) {
                    hit = n;
                    break;
                }
        }
        return true;
    }

    void seekReplay(Game &g, int &cursor, int end) {
        int hit = -1;
        while (cursor > end) {
            g.undo();
            --cursor;
        }
        while (cursor < end) apply(g, data.review.stream.actions[cursor++], hit);
    }

    Game *create(const Codec::PlayState &s) const {
        if (s.layout.rows()) return new Game(s.layout);
        return new Game(s.rows, s.cols, s.mines, randomSeed());
    }
    void seek(int cursor, bool cancellable) {
        while (data.play.cursor > cursor && (!cancellable || task.running())) {
            data.game->undo();
            --data.play.cursor;
        }
        while (data.play.cursor < cursor && (!cancellable || task.running()))
            apply(*data.game, data.play.actions[data.play.cursor++], data.exploded);
    }
    void begin(const Codec::PlayState &s, int cursor) {
        data.opening.clear();
        data.play = s;
        data.game.reset(create(data.play));
        data.game->enableUndo();
        data.play.cursor = 0;
        seek(cursor, false);
    }
    bool record(Review::Action a) {
        if (a.kind == Review::Action::Kind::Open && !data.game->generated() && !data.game->flags().test(a.cell)) {
            // 在 Game 记录首击之前布雷，撤销首击也不改变这张雷图。
            data.game->generate(a.cell);
            data.play.layout = data.game->mines();
        }
        if (!apply(*data.game, a, data.exploded)) return false;
        data.play.actions.resize(data.play.cursor);
        data.play.actions.push_back(a);
        ++data.play.cursor;
        return true;
    }
    void automatic() {
        Game &board = *data.game;
        // 使用引擎给出的必安格，逐次交由 Game 揭格，以保留每次实际执行的原始操作。
        while (board.state() == Game::State::Running) {
            data.safe.clear();
            auto collect = [&](int cell) { if (!board.flags().test(cell)) data.safe.push_back(cell); };
            Position::State &p = board.position();
            p.basic.safeCells(collect);
            if (!data.safe.size) {
                const Position::ProbabilityResult probability = Position().analyzeProbability(p, board.positions());
                if (Cancellation::Check().cancelled()) return;
                Position().safeCells(p, probability, board.positions().probabilities, collect);
            }
            if (!data.safe.size) break;
            for (int i = 0; i < data.safe.size && board.state() == Game::State::Running; ++i) record({Review::Action::Kind::Open, data.safe[i]});
        }
    }

    void set(SessionData::Analysis &analysis, const Codec::AnalysisState &b) {
        const Codec::AnalysisState &old = analysis.board;
        const bool changed = b.rows != old.rows || b.cols != old.cols || b.mines != old.mines ||
                             !std::equal(b.cells[0], b.cells[0] + b.rows * b.cols, old.cells[0]);
        const bool candidatesChanged = !(b.candidates == old.candidates);
        if (changed || candidatesChanged || b.opens != old.opens || !(b.flags == old.flags))
            analysis.invalidate(changed, candidatesChanged);
        analysis.board = b;
    }
    bool check(SessionData::Analysis &analysis) {
        SessionData::Search &search = analysis.probability;
        if (!search.position) {
            const Codec::AnalysisState &b = analysis.board;
            probability::ObservedBoard::Result board(b.rows, b.cols, b.mines);
            for (int i = 0; i < b.rows * b.cols; ++i) {
                const char c = b.cells[0][i];
                if (c == 'M') board.cells[0][i] = probability::ObservedBoard::CellState::ForcedMine;
                else if (c == 'S') board.cells[0][i] = probability::ObservedBoard::CellState::ForcedSafe;
                else if (c >= '0' && c <= '8') board.cells[0][i] = (probability::ObservedBoard::CellState)(c - '0');
            }
            const Position::CheckedResult checked = Position().analyzeChecked(board, search.pool, search.pool.probabilities);
            if (!task.running()) {
                search.reset();
                return false;
            }
            analysis.error = checked.error;
            search.position.reset(new Position::State(checked.state));
        }
        return analysis.error == Position::CheckError::None;
    }
    void start(const SessionData::Analysis &analysis, SessionData::Search &search, bool playing) {
        search.position.reset(new Position::State(analysis.probability.position->board));
        Position().rebuild(*search.position, search.pool);
        search.position->flags = analysis.board.flags;
        // 游玩时新插但未用过的旗不计击，分析草稿没有用旗历史。
        search.position->usedFlags = playing ? data.game->position().usedFlags : analysis.board.flags;
        search.position->opens = analysis.board.opens;
    }
    bool loadReplay(const Codec::PlayState &s) {
        std::unique_ptr<Game> trial(create(s));
        trial->enableUndo();
        int hit = -1;
        for (int i = 0; i < s.actions.size; ++i)
            if (!apply(*trial, s.actions[i], hit)) return false;
        data.review.stream = s;
        data.review.frames.clear();
        data.review.scored = data.review.viewing = 0;
        data.review.cursor = (int)s.actions.size;
        data.review.browsing.reset(create(s));
        data.review.browsing->enableUndo();
        data.review.scoring.swap(trial);
        trial.reset(create(s));
        Review::Frame frame;
        int first = 0;
        while (Review().next(*trial, s.actions, first, frame)) {
            data.review.frames.push_back(frame);
            frame.move.apply(*trial);
            first = frame.decision + 1;
        }
        return true;
    }

    bool probabilities(Position::State &p, Position::Pool &pool) {
        const Position::ProbabilityResult result = Position().analyzeProbability(p, pool);
        if (!task.running()) return interrupted();
        if (!std::isfinite(result.totalWays)) return fail("BudgetExceeded");
        return done([&](JsonWriter &out) { writer.writeProbability(out, result, p, pool); });
    }

    bool preparePlayProbability(Position::ProbabilityResult &out, bool &include) {
        Game &game = *data.game;
        include = includeProbability && game.state() == Game::State::Running && data.play.rows * data.play.cols <= 1024;
        if (!include) return true;
        out = Position().analyzeProbability(game.position(), game.positions());
        return task.running();
    }

    void writePlay(JsonWriter &out, bool include, const Position::ProbabilityResult &prob) {
        using Kind = Review::Action::Kind;
        Game &game = *data.game;
        out.object();
        out.key("board"); writer.writeBoard(out, visible(game));
        out.key("state"); out.string(game.state() == Game::State::Running ? "Running" : game.state() == Game::State::Won ? "Won" : "Lost");
        out.key("generated"); out.boolean(game.generated());
        out.key("cursor"); out.integer(data.play.cursor);
        out.key("length"); out.integer(data.play.actions.size);
        out.key("actions"); out.array();
        for (int i = 0; i < data.play.actions.size; ++i) {
            const Review::Action &action = data.play.actions[i];
            out.object();
            out.key("kind"); out.string(action.kind == Kind::Open ? "open" : action.kind == Kind::Chord ? "chord" :
                                        action.kind == Kind::Flag ? "flag" : "unflag");
            out.key("cell"); out.integer(action.cell);
            out.end();
        }
        out.end();
        if (!data.play.cursor && data.opening.size) {
            out.key("opening"); out.array();
            for (int i = 0; i < data.opening.size; ++i) out.integer(data.opening[i]);
            out.end();
        }
        if (include) {
            out.key("probability");
            if (std::isfinite(prob.totalWays)) writer.writeProbability(out, prob, game.position(), game.positions());
            else out.null();
        }
        out.key("clicks"); out.integer(game.clicks());
        if (game.state() != Game::State::Running) {
            out.key("layout"); out.string(writer.layoutText(data.play.layout));
            out.key("threeBV"); out.integer(zini::ThreeBV().threeBV(game.mines()));
            out.key("solvedThreeBV"); out.integer(zini::ThreeBV().solvedThreeBV(game.mines(), game.position().board));
            if (game.state() == Game::State::Lost) {
                out.key("exploded"); out.integer(data.exploded);
            }
        }
        out.end();
    }
    bool play() {
        Position::ProbabilityResult prob{};
        bool include = false;
        if (!preparePlayProbability(prob, include)) return interrupted();
        return done([&](JsonWriter &out) { writePlay(out, include, prob); });
    }

    bool replay(const Codec::PlayState &s) {
        if (!loadReplay(s)) return fail("InvalidRequest");
        return object([&](JsonWriter &out) {
            out.key("generated"); out.boolean(data.review.browsing->generated());
            out.key("length"); out.integer(data.review.frames.size);
            writer.dimensions(out, s.rows, s.cols, s.mines);
        });
    }

    bool edit(const Endpoints::Edit &edit) {
        if (!data.draft.board.rows) return fail("InvalidState");
        Codec::AnalysisState b = data.draft.board;
        const int size = b.rows * b.cols;
        for (int i = 0; i < edit.changes.size; ++i) {
            const Endpoints::Edit::Change change = edit.changes[i];
            if (change.cell >= size) return fail("InvalidRequest");
            b.cells[0][change.cell] = change.value;
            if (change.value >= '0' && change.value <= '8') b.flags.reset(change.cell);
        }
        auto assign = [&](DynamicBitset &bits, const vector<int> &cells) {
            bits.resize(size);
            bits.clear();
            for (int i = 0; i < cells.size; ++i) {
                if (cells[i] >= size || bits.test(cells[i])) return false;
                bits.set(cells[i]);
            }
            return true;
        };
        if (edit.setOpens) b.opens = edit.opens;
        if ((edit.setFlags && !assign(b.flags, edit.flags)) || (edit.setCandidates && !assign(b.candidates, edit.candidates)) ||
            b.opens > (std::numeric_limits<int>::max)() - b.flags.popcount()) return fail("InvalidRequest");
        for (int i = 0; i < size; ++i)
            if (b.cells[0][i] >= '0' && b.cells[0][i] <= '8' && b.flags.test(i)) return fail("InvalidRequest");
        set(data.draft, b);
        return board();
    }

    bool configure(const Endpoints::Config &s, int rows, int cols, int mines, ThrP::Config &config, const char *&error) {
        using Fallback = ThrP::Config::Fallback;
        const bool network = s.fallback == Fallback::Network;
        if (s.fallback == Fallback::None || (network && !thrp::Network().supports(rows, cols, mines))) return true;
        if (network && !data.model) {
            error = "ModelUnavailable";
            return false;
        }
        if (!s.hasWinRate) return false;
        if (network) config = ThrP::Config(s.exact, ThrP::Config::Network{{0}, s.win});
        else config = ThrP::Config(s.exact, thrp::JavaSafeEff::Config{s.win});
        return true;
    }


    SessionData::Analysis *analysis(bool playing) {
        if (playing) return data.game && data.game->state() == Game::State::Running ? &data.playSearch : nullptr;
        return data.draft.board.rows ? &data.draft : nullptr;
    }
    bool snapshot(const SessionData::Analysis &a, bool win) {
        if (task.yielding()) return false;
        task.commit();
        writer.search(send, a, win, nullptr, task.cancelled());
        return true;
    }
    bool advance(SessionData::Analysis &a, bool win, unsigned long long &remaining) {
        while (remaining && (win ? a.anytime.searching() : a.exact.searching())) {
            if (!task.running()) break;
            if (win) {
                const long long nodes = a.winResult.anytime->nodes;
                WinRate().advance(*a.win.position, a.win.pool, std::min(remaining, 4096ULL), a.anytime, a.winResult);
                remaining -= std::min(remaining, (unsigned long long)(a.winResult.anytime->nodes - nodes));
            } else {
                const unsigned long long queries = a.thrResult.bruteForce->queries;
                ThrP().advance(std::min(remaining, 256ULL), a.exact, a.thrResult);
                remaining -= a.thrResult.bruteForce->queries - queries;
            }
            if (remaining && (win ? a.anytime.searching() : a.exact.searching())) {
                task.boundary();
                if (progress) task.publish([&](TaskManager::Selection choice) { return writer.search(send, a, win, &choice, false); });
            }
        }
        return snapshot(a, win);
    }

    bool finder() {
        if (task.yielding()) return false;
        task.commit();
        writer.finder(send, *data.finder, nullptr, task.cancelled());
        return true;
    }
    bool find(unsigned long long &remaining) {
        using Status = SessionData::Finder::Status;
        if (!data.finder) return fail("NoTask");
        SessionData::Finder &f = *data.finder;
        if (f.status != Status::Searching) return fail("InvalidRequest");
        const zini::EffBoardGen::Progress previous = f.progress;
        int quota = (int)remaining;
        auto onHit = [&](zini::EffBoardResult &hit) {
            if (task.commit()) {
                f.result.mines.swap(hit.mines);
                f.result.opening.swap(hit.opening);
                f.result.threeBV = hit.threeBV;
                f.result.dom = hit.dom;
                f.status = Status::Found;
            }
            return false;
        };
        // 引擎串行回调各线程的合计数。只发布计数，不在回调里读搜索池或重入求解器。
        auto count = [&](const zini::EffBoardGen::Progress &p) {
            f.progress = {previous.attempts + p.attempts, previous.domCalls + p.domCalls};
            if (progress) task.publish([&](TaskManager::Selection choice) { return writer.finder(send, f, &choice, false); });
            task.boundary();
        };
        f.nextSeed = zini::EffBoardGen().find(f.rows, f.cols, f.mines, f.nextSeed, f.config, f.threads, quota,
                                              {onHit, [&] { return task.running(); }, count});
        if (remaining) {
            remaining -= f.progress.attempts - previous.attempts;
            if (!remaining) task.commit();
        }
        return finder();
    }
};

template <class Work>
bool Session::Endpoints::submit(const Work &work, const std::function<void()> &onCancel) {
    session.manager.submit(taskId, detail, route->policy,
        [&data = session.data, send = send, progress = progress, include = probability, work = work](TaskManager::Context &task) mutable {
            Execution execution{data, task, send, progress, include, {}};
            return work(execution);
        }, onCancel);
    return true;
}

template <class Work> bool Session::Endpoints::submit(const Work &work) {
    return submit(work, [send = send] { Writer().cancel(send); });
}

// 批次之间被替换时，计算线程仍能读到本次续算的最后结果。未执行的请求没有快照。
template <class Work, class Snapshot> bool Session::Endpoints::advanceTask(const Work &work, const Snapshot &snapshot) {
    const std::shared_ptr<bool> paused = std::make_shared<bool>(false);
    return submit([paused, work = work](Execution &e) mutable {
        if (work(e)) return true;
        *paused = true;
        return false;
    }, [paused, snapshot, &data = session.data, send = send] {
        if (*paused) snapshot(data, send);
        else Writer().cancel(send);
    });
}

bool Session::Endpoints::refresh() {
    return submit([](Execution &e) {
        e.data.finder.reset();
        e.data.draft.invalidate(true, true);
        e.data.playSearch.invalidate(true, true);
        return e.object([&](JsonWriter &out) {
            const thrp::NetworkType::Model *model = e.data.model.get();
            out.key("version"); out.string("0.18");
            out.key("buildTime"); out.string(__DATE__ " " __TIME__);
            out.key("templateCount"); out.integer(winrate::TemplateData().count());
            out.key("maxThreads"); out.integer(e.threads());
            out.key("modelLoaded"); out.boolean(model != nullptr);
            out.key("conditional"); out.boolean(model && model->conditional());
            out.key("modelRows"); out.integer(model ? model->rows() : 0);
            out.key("modelCols"); out.integer(model ? model->cols() : 0);
        });
    });
}

bool Session::Endpoints::newGame() {
    int rows, cols, mines;
    if (!spec(0, rows, cols, mines) || mines == rows * cols) return false;
    return submit([rows, cols, mines](Execution &e) {
        e.begin({rows, cols, mines, {}, {}, 0}, 0);
        return e.play();
    });
}

bool Session::Endpoints::playAction() {
    Review::Action a{};
    const bool automatic = text(field("kind")) == "playUntilNoSafe";
    if (!automatic && !action(0, a)) return false;
    return submit([automatic, a](Execution &e) {
        if (!e.data.game) return e.fail("InvalidState");
        if (automatic) e.automatic();
        else {
            if (a.cell >= e.data.play.rows * e.data.play.cols) return e.fail("InvalidRequest");
            if (!e.record(a)) return e.fail("IllegalAction");
        }
        return e.play();
    });
}

bool Session::Endpoints::seek() {
    int cursor;
    if (!number(field("cursor"), cursor)) return false;
    return submit([cursor](Execution &e) {
        if (!e.data.game) return e.fail("InvalidState");
        if (cursor > e.data.play.actions.size) return e.fail("InvalidRequest");
        const int previous = e.data.play.cursor;
        e.seek(cursor, true);
        Position::ProbabilityResult prob{};
        bool include = false;
        if (!e.task.running() || !e.preparePlayProbability(prob, include) || !e.task.commit()) {
            e.seek(previous, false);
            return e.interrupted();
        }
        return e.done([&](JsonWriter &out) { e.writePlay(out, include, prob); });
    });
}

bool Session::Endpoints::playProbability() {
    return submit([](Execution &e) {
        if (!e.data.game || e.data.game->state() != Game::State::Running) return e.fail("InvalidState");
        return e.probabilities(e.data.game->position(), e.data.game->positions());
    });
}

bool Session::Endpoints::result() {
    return submit([](Execution &e) {
        if (!e.data.game || e.data.game->state() == Game::State::Running) return e.fail("InvalidState");
        const Grid<char> &layout = e.data.game->mines();
        const int clicks = std::min(layout.rows(), layout.cols()) <= 16 ? zini::Dom().minimum(layout) : -1;
        return e.object([&](JsonWriter &out) { out.key("zini"); out.integer(clicks); });
    });
}

bool Session::Endpoints::toReview() {
    return submit([](Execution &e) {
        if (!e.data.game || e.data.game->state() == Game::State::Running) return e.fail("InvalidState");
        return e.replay(e.data.play);
    });
}

bool Session::Endpoints::toAnalysis() {
    return submit([](Execution &e) {
        if (!e.data.game) return e.fail("InvalidState");
        e.set(e.data.draft, e.visible(*e.data.game));
        return e.board();
    });
}

bool Session::Endpoints::toEditor() {
    return submit([](Execution &e) {
        if (!e.data.game) return e.fail("InvalidState");
        const Codec::PlayState &s = e.data.play;
        if (e.data.game->generated()) return e.layout(e.data.game->mines(), s.mines);
        const U128 seed = e.randomSeed();
        Random random(seed.lo, seed.hi);
        Grid<char> layout(s.rows, s.cols, 0);
        Minefield().generate(layout, s.mines, random);
        return e.layout(layout, s.mines);
    });
}

bool Session::Endpoints::inspect() {
    const int source = field("board"), show = field("showDom"), limit = field("budget");
    std::shared_ptr<Codec::EditorState> state = std::make_shared<Codec::EditorState>();
    Codec::EditorState &b = *state;
    long long max = -1;
    if (!spec(source, b.rows, b.cols, b.mines) || show < 0 || input[show].kind != Json::Boolean ||
        (limit >= 0 && (!input.integer(limit, max) || max < -1 || max > (std::numeric_limits<int>::max)())) ||
        !layout(field(source, "layout"), b.rows, b.cols, b.mines, b.layout)) return false;
    return submit([state, dom = input.value(show) == "true", budget = (int)max](Execution &e) {
        const Codec::EditorState &board = *state;
        Game game(board.layout);
        std::string numbers;
        for (int i = 0; i < board.rows * board.cols; ++i) numbers += (char)('0' + game.number(i % board.cols, i / board.cols));
        const int clicks = dom ? zini::Dom().plan(board.layout, budget, e.data.moves) : 0;
        if (!e.task.commit()) return e.interrupted();
        e.data.editor = board;
        return e.object([&](JsonWriter &out) {
            out.key("numbers"); out.string(numbers);
            out.key("threeBV"); out.integer(zini::ThreeBV().threeBV(board.layout));
            if (dom) {
                out.key("clicks"); out.integer(clicks);
                out.key("moves"); out.array();
                for (int i = 0; i < e.data.moves.size; ++i) e.writer.writeMove(out, e.data.moves[i]);
                out.end();
            }
        });
    });
}

bool Session::Endpoints::editorPlay() {
    return submit([](Execution &e) {
        const Codec::EditorState &b = e.data.editor;
        if (b.rows * b.cols == b.mines) return e.fail("InvalidState");
        e.begin({b.rows, b.cols, b.mines, b.layout, {}, 0}, 0);
        return e.play();
    });
}

bool Session::Endpoints::setBoard() {
    std::shared_ptr<Codec::AnalysisState> state = std::make_shared<Codec::AnalysisState>();
    if (!board(*state)) return false;
    return submit([state](Execution &e) {
        e.set(e.data.draft, *state);
        return e.board();
    });
}

bool Session::Endpoints::editBoard() {
    std::shared_ptr<Edit> changes = std::make_shared<Edit>();
    if (!edit(*changes)) return false;
    return submit([changes](Execution &e) { return e.edit(*changes); });
}

bool Session::Endpoints::analysisProbability() {
    return submit([](Execution &e) {
        SessionData::Analysis &a = e.data.draft;
        if (!a.board.rows) return e.fail("InvalidState");
        if (!e.check(a)) return e.object([&](JsonWriter &out) {
            const char *names[] = {"None", "BasicConflict", "MineCountConflict", "ComponentConflict"};
            out.key("totalWays"); out.integer(0);
            out.key("mineProbability"); out.array(); out.end();
            out.key("checkError"); out.string(names[(int)a.error]);
        });
        return e.probabilities(*a.probability.position, a.probability.pool);
    });
}

bool Session::Endpoints::cell() {
    int cell;
    winrate::LongTermRisk::Config risk{};
    const int id = field("risk");
    if (!number(field("cell"), cell) || (id >= 0 &&
        (!number(field(id, "prefix"), risk.prefix) || !risk.prefix || risk.prefix > winrate::TemplateData().count() ||
         !number(field(id, "eventLimit"), risk.eventLimit) || !risk.eventLimit))) return false;
    return submit([cell, risk, analyze = id >= 0](Execution &e) {
        SessionData::Analysis &a = e.data.draft;
        if (!a.board.rows || !e.check(a)) return e.fail("InvalidState");
        Position::State &p = *a.probability.position;
        Position::Pool &pool = a.probability.pool;
        if (cell >= a.board.rows * a.board.cols || probability::ObservedBoard().isNumber(p.board.cells[0][cell])) return e.fail("InvalidRequest");
        const Position::ProbabilityResult result = Position().analyzeProbability(p, pool);
        if (!e.task.running() || !std::isfinite(result.totalWays)) return e.fail("BudgetExceeded");
        const double mine = (double)probability::Probability().mineProbability(result.boxes, pool.probabilities, cell, p.basic, p.structure);
        winrate::LongTermRisk::Result r;
        if (analyze) {
            winrate::LongTermRisk().analyze(p, pool, cell, risk, a.riskPool, r);
            if (!e.task.running()) return e.interrupted();
        }
        probability::Observe::Result outcomes{};
        if (p.board.cells[0][cell] == probability::ObservedBoard::CellState::ForcedMine) outcomes.probability[9] = 1;
        else Position().observe(p, result, pool.probabilities, cell, outcomes);
        return e.object([&](JsonWriter &out) {
            out.key("cell"); out.integer(cell);
            out.key("mineProbability"); out.number(mine);
            if (analyze) {
                out.key("risk"); out.object();
                out.key("body"); out.number((double)r.body);
                out.key("compensation"); out.number((double)r.compensation);
                out.key("restrictions"); out.array();
                for (int i = 0; i < r.restrictions.size; ++i) out.number((double)r.restrictions[i]);
                out.end(); out.end();
            }
            out.key("outcomes"); out.array();
            for (long double prob : outcomes.probability) out.number((double)prob);
            out.end();
        });
    });
}

template <bool Win> bool Session::Endpoints::start() {
    bool play;
    Config settings{};
    const int requested = field("requested");
    std::shared_ptr<vector<int>> list;
    if (requested >= 0) {
        list = std::make_shared<vector<int>>();
        if (!cells(requested, *list)) return false;
    }
    if (!playing(play) || !config(!Win, settings)) return false;
    return submit([play, settings, list](Execution &e) {
        SessionData &data = e.data;
        SessionData::Analysis *target = e.analysis(play);
        if (!target) return e.fail("InvalidState");
        SessionData::Analysis &a = *target;
        if (play) e.set(a, e.visible(*data.game));
        if (!e.check(a)) return e.fail("InvalidState");
        const Codec::AnalysisState &b = a.board;
        auto revealed = [&](int cell) { return b.cells[0][cell] >= '0' && b.cells[0][cell] <= '8'; };
        data.requested.clear();
        if (!list) {
            b.candidates.forEachSetBit([&](int cell) {
                if (!Win || !revealed(cell)) data.requested.push_back(cell);
            });
        } else {
            data.seen.resize(b.rows * b.cols);
            data.seen.clear();
            for (int i = 0; i < list->size; ++i) {
                const int cell = (*list)[i];
                if (cell >= b.rows * b.cols || data.seen.test(cell) || (Win && revealed(cell))) return e.fail("InvalidRequest");
                data.seen.set(cell);
                data.requested.push_back(cell);
            }
        }
        if constexpr (Win) {
            a.anytime.clear();
            e.start(a, a.win, play);
            WinRate().start(*a.win.position, a.win.pool, settings.win, data.requested, a.anytime, a.winResult);
            if (!e.task.commit()) {
                a.anytime.clear();
                a.win.reset();
                a.winResult = {};
                return e.interrupted();
            }
        } else {
            const char *error = "InvalidRequest";
            ThrP::Config cfg(settings.exact);
            if (!e.configure(settings, b.rows, b.cols, b.mines, cfg, error)) return e.fail(error);
            a.exact.clear();
            e.start(a, a.thr, play);
            ThrP().start(*a.thr.position, a.thr.pool, cfg, data.model.get(), data.requested, a.exact, a.thrResult);
            if (!e.task.commit()) {
                a.exact.clear();
                a.thr.reset();
                a.thrResult = {};
                return e.interrupted();
            }
        }
        return e.snapshot(a, Win);
    });
}

template <bool Win> bool Session::Endpoints::advance() {
    bool play;
    unsigned long long remaining;
    if (!playing(play)) return false;
    if constexpr (Win) {
        long long nodes;
        if (!budget(field("nodeBudget"), nodes)) return false;
        remaining = nodes;
    } else if (!count(field("queryBudget"), remaining)) return false;
    return advanceTask([play, remaining](Execution &e) mutable {
        SessionData::Analysis *a = e.analysis(play);
        if (!a) return e.fail("InvalidState");
        if (!(Win ? a->win.position : a->thr.position)) return e.fail("NoTask");
        return e.advance(*a, Win, remaining);
    }, [play](const SessionData &data, const Send &reply) {
        Writer().search(reply, play ? data.playSearch : data.draft, Win, nullptr, true);
    });
}

template <bool Win> bool Session::Endpoints::stop() {
    bool play;
    if (!playing(play)) return false;
    return submit([play](Execution &e) {
        SessionData::Analysis *a = e.analysis(play);
        if (!a) return e.fail("InvalidState");
        if (!(Win ? a->win.position : a->thr.position)) return e.fail("NoTask");
        if constexpr (Win) {
            a->anytime.clear();
            a->win.reset();
        } else {
            a->exact.clear();
            a->thr.reset();
        }
        return e.snapshot(*a, Win);
    });
}

bool Session::Endpoints::findStart() {
    int rows, cols, mines, threads = 1;
    U128 first;
    zini::EffBoardGen::Config options;
    const int verify = field("verifyDom");
    if (verify < 0 || input[verify].kind != Json::Boolean) return false;
    options.verifyDom = input.value(verify) == "true";
    if (!spec(0, rows, cols, mines) || mines == rows * cols || !seed(field("seed"), first) ||
        !ratio(field("target"), options.target) || !options.target.numerator || (field("threads") >= 0 && !number(field("threads"), threads))) return false;
    return submit([rows, cols, mines, threads, first, options](Execution &e) {
        e.data.finder = std::make_unique<SessionData::Finder>(rows, cols, mines, std::clamp(threads, 1, e.threads()), first, options);
        return e.finder();
    });
}

bool Session::Endpoints::find() {
    int attempts = 0;
    const int limit = field("attemptBudget");
    if (limit < 0 && !taskId) return false;
    if (limit >= 0 && (!number(limit, attempts) || !attempts)) return false;
    return advanceTask([remaining = (unsigned long long)attempts](Execution &e) mutable { return e.find(remaining); },
        [](const SessionData &data, const Send &reply) { Writer().finder(reply, *data.finder, nullptr, true); });
}

bool Session::Endpoints::findStop() {
    return submit([](Execution &e) {
        using Status = SessionData::Finder::Status;
        if (!e.data.finder) return e.fail("NoTask");
        if (e.data.finder->status == Status::Searching) e.data.finder->status = Status::Stopped;
        return e.finder();
    });
}

bool Session::Endpoints::accept() {
    return submit([](Execution &e) {
        if (!e.data.finder) return e.fail("NoTask");
        const SessionData::Finder &f = *e.data.finder;
        if (f.status != SessionData::Finder::Status::Found) return e.fail("InvalidState");
        e.begin({f.rows, f.cols, f.mines, f.result.mines, {}, 0}, 0);
        e.data.opening = f.result.opening;
        return e.play();
    });
}

bool Session::Endpoints::load() {
    const int id = field("fragment");
    if (id < 0) {
        std::shared_ptr<Codec::PlayState> state = std::make_shared<Codec::PlayState>();
        if (!replay(*state)) return false;
        return submit([state](Execution &e) { return e.replay(*state); });
    }
    if (input[id].kind != Json::String) return false;
    return submit([url = input.value(id)](Execution &e) {
        Codec::PlayState s{};
        if (!Codec().decode(url, s)) return e.fail("InvalidRequest");
        return e.replay(s);
    });
}

template <Session::Endpoints::Mode Target> bool Session::Endpoints::browse() {
    int index;
    if (!number(field("index"), index)) return false;
    return submit([index](Execution &e) {
        SessionData::Replay &r = e.data.review;
        if (!r.scoring) return e.fail("InvalidState");
        if (index > r.frames.size) return e.fail("InvalidRequest");
        const bool more = index < r.frames.size;
        const int end = more ? r.frames[index].first : (int)r.stream.actions.size;
        if constexpr (Target == Mode::Play) {
            if (!more) return e.fail("InvalidRequest");
            e.begin(r.stream, end);
            e.data.play.actions.resize(end);
            return e.play();
        }
        Game &game = *r.browsing;
        e.seekReplay(game, r.viewing, end);
        if constexpr (Target == Mode::Analysis) {
            e.set(e.data.draft, e.visible(game));
            return e.board();
        }
        return e.object([&](JsonWriter &out) {
            out.key("board"); e.writer.writeBoard(out, e.visible(game));
            out.key("clicks"); out.integer(game.clicks());
            if (more) {
                out.key("move"); e.writer.writeMove(out, r.frames[index].move);
            }
        });
    });
}

bool Session::Endpoints::reviewEditor() {
    return submit([](Execution &e) {
        const SessionData::Replay &r = e.data.review;
        if (!r.browsing || !r.browsing->generated()) return e.fail("InvalidState");
        return e.layout(r.browsing->mines(), r.stream.mines);
    });
}

bool Session::Endpoints::next() {
    const std::string mode = text(field("mode"));
    const bool efficiency = mode == "Efficiency";
    Config settings{};
    bool play;
    if ((!efficiency && mode != "WinRate") || !playing(play) || !config(efficiency, settings)) return false;
    return submit([efficiency, settings, rating = std::shared_ptr<Review::State>()](Execution &e) mutable {
        SessionData::Replay &r = e.data.review;
        if (!r.scoring) return e.fail("InvalidState");
        const char *error = "InvalidRequest";
        ThrP::Config thr(settings.exact);
        if (efficiency && !e.configure(settings, r.stream.rows, r.stream.cols, r.stream.mines, thr, error)) return e.fail(error);
        if (r.scored == r.frames.size) return e.object([](JsonWriter &out) { out.key("done"); out.boolean(true); });
        const Review::Frame &frame = r.frames[efficiency ? r.frames.size - 1 - r.scored : r.scored];
        Game &game = *r.scoring;
        const int previous = r.cursor;
        e.seekReplay(game, r.cursor, frame.first);
        if (!rating) rating = std::make_shared<Review::State>(game.position());
        while (e.task.running()) {
            const bool complete = efficiency ? Review().advance(game, frame.move, thr, e.data.model.get(), *rating)
                                             : Review().advance(game, frame.move, settings.win, *rating);
            if (complete) {
                if (!e.task.commit()) break;
                const Codec::AnalysisState beforeBoard = e.visible(game);
                const int beforeClicks = game.clicks();
                e.seekReplay(game, r.cursor, frame.decision + 1);
                ++r.scored;
                const int endClicks = game.clicks();
                return e.object([&](JsonWriter &out) {
                    out.key("board"); e.writer.writeBoard(out, beforeBoard);
                    out.key("clicks"); out.integer(beforeClicks);
                    if (efficiency) e.writer.writeRating(out, frame, rating->efficiency);
                    else e.writer.writeRating(out, frame, rating->win);
                    out.key("endClicks"); out.integer(endClicks);
                });
            }
            e.task.boundary();
        }
        // 每次退出都恢复游标。仅让位时闭包继续持有本手的评分进度。
        e.seekReplay(game, r.cursor, previous);
        return e.interrupted();
    });
}

bool Session::Endpoints::encode() {
    const std::string name = text(field("mode"));
    Mode mode;
    if (name == "Play") mode = Mode::Play;
    else if (name == "Analysis") mode = Mode::Analysis;
    else if (name == "Editor") mode = Mode::Editor;
    else if (name == "Reviewer") mode = Mode::Reviewer;
    else return false;
    return submit([mode](Execution &e) {
        const SessionData &data = e.data;
        Codec codec;
        std::string url;
        if (mode == Mode::Reviewer && data.review.scoring) url = codec.encode(data.review.stream);
        else if (mode == Mode::Play && data.game) url = codec.encode(data.play);
        else if (mode == Mode::Analysis && data.draft.board.rows) url = codec.encode(data.draft.board);
        else if (mode == Mode::Editor && data.editor.rows) url = codec.encode(data.editor);
        if (url.empty()) return e.fail("InvalidState");
        return e.object([&](JsonWriter &out) { out.key("fragment"); out.string(url); });
    });
}

bool Session::Endpoints::decode() {
    const int id = field("fragment");
    if (id < 0 || input[id].kind != Json::String) return false;
    return submit([url = input.value(id)](Execution &e) {
        Codec codec;
        if (url.starts_with("#p")) {
            Codec::PlayState s{};
            if (!codec.decode(url, s)) return e.fail("InvalidFragment");
            e.begin(s, s.cursor);
            Position::ProbabilityResult prob{};
            bool include = false;
            if (!e.preparePlayProbability(prob, include)) return e.interrupted();
            return e.object([&](JsonWriter &out) {
                out.key("mode"); out.string("Play");
                out.key("state"); e.writePlay(out, include, prob);
            });
        }
        if (url.starts_with("#a")) {
            Codec::AnalysisState b{};
            if (!codec.decode(url, b)) return e.fail("InvalidFragment");
            e.set(e.data.draft, b);
            return e.object([&](JsonWriter &out) {
                out.key("mode"); out.string("Analysis");
                out.key("state"); e.writer.writeBoard(out, b);
            });
        }
        Codec::EditorState b{};
        if (!codec.decode(url, b)) return e.fail("InvalidFragment");
        return e.object([&](JsonWriter &out) {
            out.key("mode"); out.string("Editor");
            out.key("state"); e.writer.writeLayout(out, b.layout, b.mines);
        });
    });
}

bool Session::loadModel(span<const unsigned char> bytes) {
    std::unique_ptr<thrp::NetworkType::Model> model(new thrp::NetworkType::Model);
    if (!model->loadBundle(bytes)) return false;
    data.model.swap(model);
    return true;
}

#ifdef __EMSCRIPTEN__
void Session::signal(std::string_view path, long long id, int revision, int detail) {
    if (id) manager.control(id, !revision, {revision, detail});
    else {
        const Endpoints::Route *route = Endpoints(*this).lookup(path);
        manager.preview(route ? &route->policy : nullptr);
    }
}

bool Session::resume(const std::function<void()> &poll) { return manager.resume(poll); }
#else
void Session::close() { manager.close(); }
#endif

bool Session::handle(const std::string &path, const std::string &body, const Send &send, bool progress) {
    Endpoints parser(*this);
    JsonValue &input = parser.input;
    const bool valid = parseJson(body, input);
    const bool stop = path == "/api/task/stop";
    if (stop || path == "/api/task/detail") {
        if (!valid) return false;
        long long id;
        TaskManager::Selection choice{};
        if (stop) {
            if (!input.integer(0, id) || id <= 0) return false;
        } else {
            if (input[0].kind != JsonValue::Kind::Object) return false;
            const int task = input.find(0, "task"), detail = input.find(0, "detail"), revision = input.find(0, "revision");
            long long value, version;
            if (task < 0 || detail < 0 || revision < 0 || !input.integer(task, id) || id <= 0 ||
                !input.integer(detail, value) || value < -1 || value > (std::numeric_limits<int>::max)() ||
                !input.integer(revision, version) || version <= 0 || version > (std::numeric_limits<int>::max)()) return false;
            choice = {(int)version, (int)value};
        }
        manager.control(id, stop, choice);
        send("true", true);
        return true;
    }
    auto fail = [&](const char *error) {
        Writer().failure(error, send);
        return true;
    };
    if (!valid) return fail("InvalidJson");
    if (input[0].kind != JsonValue::Kind::Object) return fail("InvalidRequest");
    const int task = parser.field("task"), detail = parser.field("detail"), probability = parser.field("probability");
    if (task >= 0 && (!input.integer(task, parser.taskId) || parser.taskId <= 0)) return fail("InvalidRequest");
    parser.route = parser.lookup(path);
    if (!parser.route) return fail("UnknownEndpoint");
    if (detail >= 0) {
        long long value;
        if (!input.integer(detail, value) || value < -1 || value > (std::numeric_limits<int>::max)()) return fail("InvalidRequest");
        parser.detail = (int)value;
    }
    if (probability >= 0 && input[probability].kind != JsonValue::Kind::Boolean) return fail("InvalidRequest");
    parser.probability = probability >= 0 && input.value(probability) == "true";
    parser.send = send;
    parser.progress = progress;
    if (!(parser.*parser.route->prepare)()) return fail("InvalidRequest");
    return true;
}

} // 命名空间 mss::ui
