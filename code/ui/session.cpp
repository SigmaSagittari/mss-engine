#include "ui/internal/session.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <random>
#include <sstream>
#include <system_error>

#ifdef __EMSCRIPTEN__
#include <emscripten/bind.h>
#endif

#include "algo/thrp_engine/effboard_finder/splitting/reservoir.h"
#include "algo/thrp_engine/thrp.h"
#include "algo/thrp_engine/move_proof/isolated_island.h"
#include "algo/thrp_engine/dom/dom.h"
#include "algo/thrp_engine/effboard_finder/eff_opening.h"
#include "algo/winrate_engine/long_term_risk/long_term_risk.h"
#include "core/algorithm/neighbors.h"
#include "core/algorithm/rng.h"
#include "core/compiler.h"
#include "core/config.h"
#include "core/assert.h"

namespace mss::UI {

struct Session::FormField {
    std::string name;
    std::string text;
};

struct Session::Workspace {
    Grid<char> layout;
    EffOpening::Result effBoard;
};

MSS_NOINLINE Session::Workspace &Session::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

// 一次计算拥有固定盘面及其结果、缓存；后续查询只引用 id，不接受盘面修改。
struct Session::Analysis {
    int id;
    Position::Pool positions;
    Position::CheckedResult checked;

    Analysis(int id, const Position::Config &config, const probability::ObservedBoard::Result &board)
        : id(id), checked(Position().analyzeChecked(board, positions, config, positions.probabilities)) {}
    bool matches(const probability::ObservedBoard::Result &board, const Position::Config &config) const {
        const probability::ShapeSolver::Config &cachedConfig = checked.state.config().shapeSolver;
        const probability::ShapeSolver::Config &requested = config.shapeSolver;
        if (cachedConfig.order != requested.order) return false;
        const probability::ObservedBoard::Result &cached = checked.state.board;
        const int rows = board.cells.rows(), cols = board.cells.cols();
        return cached.totalMines == board.totalMines && cached.cells.rows() == rows && cached.cells.cols() == cols
            && std::equal(board.cells[0], board.cells[0] + rows * cols, cached.cells[0]);
    }

    long double mineProbability(probability::ObservedBoard::CellId cell) {
        Position::State &position = checked.state;
        const Position::ProbabilityResult probability = Position().analyzeProbability(position, positions);
        return probability::Probability().mineProbability(probability.boxes, positions.probabilities, cell, position.board, position.basic, position.structure);
    }
};

struct Session::SearchTask {
    std::unique_ptr<Analysis> analysis;
    WinRate::Pool pool;
    WinRate::Result result;
    const long long nodeLimit;
    const long double layouts;

    SearchTask(std::unique_ptr<Analysis> &source, const Config &settings, const vector<probability::ObservedBoard::CellId> &targets)
        : analysis(source.release()), nodeLimit(settings.searchNodeLimit), layouts(analysis->checked.totalWays) {
        WinRate().start(analysis->checked.state, analysis->positions, settings.winRate, targets, pool, result);
    }

    bool limitReached() const {
        return result.completion == WinRate::Result::Completion::Searching && nodeLimit != -1 && result.nodes >= nodeLimit;
    }

    void step(long long batch) {
        const long long budget = nodeLimit == -1 ? batch : (std::min)(nodeLimit - result.nodes, batch);
        WinRate().advance(analysis->checked.state, analysis->positions, budget, pool, result);
    }

    void clear() { pool.clear(analysis->positions); }
};

struct Session::SplitJob {
    using Core = Splitting<16>;
    using Count = Core::Count;
    U128 id;
    double target, limit;
    Core core;
    Core::Tree tree;
    Reservoir pool;
    Count ordinal, replay;
    std::atomic<Count> calls, roots;
    bool waiting, failed, paused;
#ifndef __EMSCRIPTEN__
    std::mutex mutex;
    std::condition_variable_any wake;
    std::jthread worker;
#endif

    SplitJob(U128 seed, double target, int capacity, Count replay)
        : id(seed), target(target), limit(0), tree(seed.lo), pool(seed.hi, capacity), ordinal(0), replay(replay),
          calls(0), roots(0), waiting(false), failed(false), paused(false) {}

    template <typename Stop> void generate(Stop stop) {
        bool pause = false;
        do {
            if (core.finished()) {
                tree = Core::Tree(id.lo + roots++);
                ordinal = 0;
            }
            core.run(tree, 1000, target, calls, [&] { return pause || stop(); }, [&](const Core::Leaf &leaf) {
                if (replay && ordinal + 1 != replay) {
                    ++ordinal;
                    return;
                }
#ifndef __EMSCRIPTEN__
                std::lock_guard<std::mutex> guard(mutex);
#endif
                pool.add(leaf, tree.seed, ++ordinal);
                pause = paused || (waiting && pool.ready(limit));
            });
            if (replay && core.finished() && ordinal < replay) {
#ifndef __EMSCRIPTEN__
                std::lock_guard<std::mutex> guard(mutex);
#endif
                failed = true;
                return;
            }
        } while (!pause && !stop());
    }

#ifndef __EMSCRIPTEN__
    void start() {
        if (!worker.joinable()) worker = std::jthread([this](std::stop_token stop) {
            FloatingPoint().initializeThread();
            while (!stop.stop_requested()) {
                std::unique_lock<std::mutex> guard(mutex);
                wake.wait(guard, stop, [&] { return !paused && !failed && (!waiting || !pool.ready(limit)); });
                if (stop.stop_requested()) break;
                guard.unlock();
                generate([&] { return stop.stop_requested(); });
                wake.notify_all();
            }
        });
        wake.notify_all();
    }
#endif
};

Session::Session()
#ifdef __EMSCRIPTEN__
    : nextAnalysis_(1), stopped_(false), config_(false), searchRunning_(false) {}
#else
    : nextAnalysis_(1), stopped_(false), token_(generateSessionToken()), config_(true), searchRunning_(false) {}
#endif

Session::~Session() {
    stopAnalysis();
}

std::string Session::index(std::string content) const {
    const Config &config = config_;
    auto replace = [&](const std::string &marker, const std::string &replacement) {
        content.replace(content.find(marker), marker.size(), replacement);
    };
    replace("__MSS_TOKEN__", token_);
    const winrate::AnytimeSearch::Config &anytime = *config.winRate.anytime;
    const winrate::BruteForce::Config &exact = *config.winRate.exact;
    replace("__MSS_SEARCH_ROOT_WIDTH__", std::to_string(anytime.rootWidth));
    replace("__MSS_SEARCH_MIDDLE_WIDTH__", std::to_string(anytime.secondWidth));
    replace("__MSS_SEARCH_DEEP_WIDTH__", std::to_string(anytime.deeperWidth));
    replace("__MSS_TEMPLATE_PREFIX__", std::to_string(anytime.templatePrefix));
    replace("__MSS_TEMPLATE_COUNT__", std::to_string(LongTermRisk().templateCount()));
    replace("__MSS_LTR_EVENT_LIMIT__", std::to_string(anytime.risk->eventLimit));
    replace("__MSS_BRUTE_FORCE_THRESHOLD__", std::to_string(exact.layoutLimit));
    replace("__MSS_THREAD_LIMIT__", std::to_string(exact.threads));
    replace("__MSS_BRUTE_FORCE_CHECK_ALL__", exact.rootMode == winrate::BruteForce::Config::RootMode::All ? "checked" : "");
    replace("__MSS_BRUTE_FORCE_MULTITHREAD__", exact.threads > 1 ? "checked" : "");
    replace("__MSS_POLICY_NODES__", std::to_string(config.searchNodeLimit));
    const std::string buildTimeMarker = "__MSS_BUILD_TIME__";
    if (content.find(buildTimeMarker) != std::string::npos) replace(buildTimeMarker, __DATE__ " " __TIME__);
    const std::string versionMarker = "__MSS_VERSION__";
    while (content.find(versionMarker) != std::string::npos) replace(versionMarker, mss::version);
    return content;
}

const std::string &Session::token() const {
    return token_;
}

bool Session::stopped() const {
    return stopped_;
}

std::string Session::quoteJsonString(const std::string &text) const {
    std::string quoted = "\"";
    for (int i = 0; i < (int)text.size(); ++i) {
        const unsigned char ch = (unsigned char)text[i];
        if (ch == '"' || ch == '\\') {
            quoted.push_back('\\');
            quoted.push_back((char)ch);
        } else if (ch == '\n') {
            quoted += "\\n";
        } else if (ch == '\r') {
            quoted += "\\r";
        } else if (ch == '\t') {
            quoted += "\\t";
        } else if (ch < 0x20) {
            const char digits[] = "0123456789abcdef";
            quoted += "\\u00";
            quoted.push_back(digits[ch >> 4]);
            quoted.push_back(digits[ch & 15]);
        } else {
            quoted.push_back((char)ch);
        }
    }
    quoted.push_back('"');
    return quoted;
}

bool Session::parseInteger(const std::string &decimalText, int &number) const {
    const char *begin = decimalText.data();
    const char *end = begin + decimalText.size();
    const std::from_chars_result parsed = std::from_chars(begin, end, number);
    return parsed.ec == std::errc() && parsed.ptr == end;
}

std::vector<Session::FormField> Session::parseForm(const std::string &requestBody) const {
    auto decode = [](const std::string &text) {
        std::string result;
        for (std::size_t i = 0; i < text.size(); ++i) {
            if (text[i] == '+') {
                result.push_back(' ');
            } else if (text[i] == '%' && i + 2 < text.size()) {
                const auto hexDigit = [](char ch) {
                    if (ch >= '0' && ch <= '9')
                        return ch - '0';
                    if (ch >= 'a' && ch <= 'f')
                        return ch - 'a' + 10;
                    if (ch >= 'A' && ch <= 'F')
                        return ch - 'A' + 10;
                    return -1;
                };
                const int high = hexDigit(text[i + 1]);
                const int low = hexDigit(text[i + 2]);
                if (high < 0 || low < 0)
                    return std::string();
                result.push_back((char)(high * 16 + low));
                i += 2;
            } else {
                result.push_back(text[i]);
            }
        }
        return result;
    };
    std::vector<FormField> fields;
    std::size_t start = 0;
    while (start < requestBody.size()) {
        const std::size_t end = requestBody.find('&', start);
        const std::size_t fieldEnd = end == std::string::npos ? requestBody.size() : end;
        const std::size_t equals = requestBody.find('=', start);
        const std::size_t keyEnd = equals == std::string::npos || equals >= fieldEnd ? fieldEnd : equals;
        const std::size_t valueStart = equals == std::string::npos || equals >= fieldEnd ? fieldEnd : equals + 1;
        fields.push_back({decode(requestBody.substr(start, keyEnd - start)), decode(requestBody.substr(valueStart, fieldEnd - valueStart))});
        start = fieldEnd + 1;
    }
    return fields;
}

std::string Session::formFieldText(const std::vector<FormField> &fields, const std::string &fieldName) const {
    for (int i = 0; i < (int)fields.size(); ++i)
        if (fields[i].name == fieldName)
            return fields[i].text;
    return "";
}

std::string Session::encodeBoardCells(const probability::ObservedBoard::Result &board) const {
    std::string cells;
    cells.reserve(board.cells.rows() * board.cells.cols());
    for (int row = 0; row < board.cells.rows(); ++row)
        for (int col = 0; col < board.cells.cols(); ++col) {
            const probability::ObservedBoard::CellState state = board.cells[row][col];
            if (state < probability::ObservedBoard::CellState::Hidden)
                cells.push_back((char)('0' + (int)state));
            else if (state == probability::ObservedBoard::CellState::ForcedMine)
                cells.push_back('M');
            else if (state == probability::ObservedBoard::CellState::ForcedSafe)
                cells.push_back('S');
            else
                cells.push_back('?');
        }
    return cells;
}

std::string Session::generateSessionToken() const {
    std::random_device random;
    const std::uint64_t low = ((std::uint64_t)random() << 32) | (std::uint64_t)random();
    const std::uint64_t high = ((std::uint64_t)random() << 32) | (std::uint64_t)random();
    std::ostringstream token;
    token << std::hex << std::setfill('0') << std::setw(16) << low << std::setw(16) << high;
    return token.str();
}

std::string Session::error(Error code) const {
    return "{\"ok\":false,\"errorCode\":" + std::to_string((int)code) + "}";
}

bool Session::parsePositionConfig(const std::vector<FormField> &fields, Position::Config &config) {
    const std::string name = formFieldText(fields, "algo");
    probability::ShapeSolver::Config::Order algo;
    if (name == "auto")
        algo = probability::ShapeSolver::Config::Order::Auto;
    else if (name == "autoSA")
        algo = probability::ShapeSolver::Config::Order::AutoSA;
    else
        return false;
    config.shapeSolver.order = algo;
    return true;
}

bool Session::parseRisk(const std::vector<FormField> &fields, int &prefix, int &eventLimit, std::string &response) {
    if (!parseInteger(formFieldText(fields, "templatePrefix"), prefix) || prefix < 1 || prefix > LongTermRisk().templateCount()) {
        response = error(Error::TemplatePrefix);
        return false;
    }
    if (!parseInteger(formFieldText(fields, "ltrEventLimit"), eventLimit) || eventLimit < 1) {
        response = error(Error::LtrEventLimit);
        return false;
    }
    return true;
}

bool Session::parseConfig(const std::vector<FormField> &fields, Config &config, std::string &response) {
    winrate::BruteForce::Config &exact = *config.winRate.exact;
    if (!parseInteger(formFieldText(fields, "limit"), exact.layoutLimit) || exact.layoutLimit < 0) {
        response = error(Error::BruteLimit);
        return false;
    }
    if (exact.layoutLimit != 0) {
#ifndef __EMSCRIPTEN__
        if (formFieldText(fields, "multiThread") != "true") exact.threads = 1;
        else if (!parseInteger(formFieldText(fields, "maxThreads"), exact.threads) || exact.threads < 1) {
            response = error(Error::ThreadLimit);
            return false;
        }
#endif
        exact.rootMode = formFieldText(fields, "checkAllMoves") == "true" ? winrate::BruteForce::Config::RootMode::All : winrate::BruteForce::Config::RootMode::Best;
    } else config.winRate.exact.clear();
    int nodes;
    if (!parseInteger(formFieldText(fields, "nodeBudget"), nodes) || (nodes != -1 && nodes < 1)) { response = error(Error::NodeLimit); return false; }
    config.searchNodeLimit = nodes;
    winrate::AnytimeSearch::Config &anytime = *config.winRate.anytime;
    if (!parseInteger(formFieldText(fields, "rootWidth"), anytime.rootWidth) || anytime.rootWidth < 1 ||
        !parseInteger(formFieldText(fields, "middleWidth"), anytime.secondWidth) || anytime.secondWidth < 1 ||
        !parseInteger(formFieldText(fields, "deepWidth"), anytime.deeperWidth) || anytime.deeperWidth < 1) {
        response = error(Error::SearchWidth);
        return false;
    }
    return parseRisk(fields, anytime.templatePrefix, anytime.risk->eventLimit, response);
}

Session::Error Session::parseBoardParameters(const std::vector<FormField> &fields, int &rows, int &cols, int &mines) const {
    if (!parseInteger(formFieldText(fields, "rows"), rows) || !parseInteger(formFieldText(fields, "cols"), cols) || !parseInteger(formFieldText(fields, "mines"), mines))
        return Error::BoardParameters;
    if (rows < 1 || cols < 1 || rows > 100 || cols > 100 || mines < 0 || mines >= rows * cols)
        return Error::BoardRange;
    return Error::None;
}

bool Session::parseBoard(const std::vector<FormField> &fields, int &rows, int &cols, int &mines, std::string &cells, std::string &response) {
    const Error parameters = parseBoardParameters(fields, rows, cols, mines);
    if (parameters != Error::None) {
        response = error(parameters);
        return false;
    }
    cells = formFieldText(fields, "cells");
    if ((int)cells.size() != rows * cols || cells.find_first_not_of("012345678?MSG") != std::string::npos) {
        response = error(Error::BoardCells);
        return false;
    }
    return true;
}

probability::ObservedBoard::Result Session::decodeBoardCells(int rows, int cols, int mines, const std::string &encodedCells) const {
    probability::ObservedBoard::Result board(rows, cols, mines);
    for (int cell = 0; cell < rows * cols; ++cell) {
        if (encodedCells[cell] >= '0' && encodedCells[cell] <= '8')
            board.cells[cell / cols][cell % cols] = (probability::ObservedBoard::CellState)(encodedCells[cell] - '0');
        else if (encodedCells[cell] == 'M')
            board.cells[cell / cols][cell % cols] = probability::ObservedBoard::CellState::ForcedMine;
        else if (encodedCells[cell] == 'S')
            board.cells[cell / cols][cell % cols] = probability::ObservedBoard::CellState::ForcedSafe;
    }
    return board;
}

bool Session::parseCandidates(const std::vector<FormField> &fields, const std::string &cells, vector<int> &candidates) const {
    const std::string text = formFieldText(fields, "candidates");
    const char *end = text.data() + text.size();
    for (const char *at = text.data(); at != end;) {
        int cell;
        const std::from_chars_result parsed = std::from_chars(at, end, cell);
        if (parsed.ec != std::errc{} || cell < 0 || cell >= (int)cells.size()) return false;
        candidates.push_back(cell);
        if (parsed.ptr == end) break;
        if (*parsed.ptr != ',' || parsed.ptr + 1 == end) return false;
        at = parsed.ptr + 1;
    }
    for (int cell = 0; cell < (int)cells.size(); ++cell)
        if (cells[cell] == 'G') candidates.push_back(cell);
    if (candidates.size > 1) {
        std::sort(candidates.data, candidates.data + candidates.size);
        candidates.size = std::unique(candidates.data, candidates.data + candidates.size) - candidates.data;
    }
    return true;
}

bool Session::createAnalysis(const std::vector<FormField> &fields, std::unique_ptr<Analysis> &analysis, std::string &response, bool reuseThrP) {
    Position::Config config = config_.position;
    if (!parsePositionConfig(fields, config)) {
        response = error(Error::SolverOrder);
        return false;
    }
    int rows, cols, mines;
    std::string cells;
    if (!parseBoard(fields, rows, cols, mines, cells, response))
        return false;
    const probability::ObservedBoard::Result board = decodeBoardCells(rows, cols, mines, cells);
    if (reuseThrP && thrpAnalysis_ && thrpAnalysis_->matches(board, config))
        analysis.reset(thrpAnalysis_.release());
    else
        analysis.reset(new Analysis(nextAnalysis_++, config, board));
    // 人工快照的局部检查和全盘存在性检查由 Position 构造完成，只在输入边界读取一次。
    const Position::CheckError checked = analysis->checked.error;
    if (checked != Position::CheckError::None) {
        response = error(checked == Position::CheckError::BasicConflict ? Error::BoardLogicConflict :
                         checked == Position::CheckError::MineCountConflict ? Error::BoardMineCountConflict :
                         Error::BoardComponentConflict);
        return false;
    }
    return true;
}

std::string Session::candidateCountJson(long double layoutCount) const {
    std::ostringstream count;
    count << std::scientific << std::setprecision(6) << layoutCount;
    return quoteJsonString(count.str());
}

void Session::writeProbabilitiesJson(std::ostream &responseJson, const Position::State &position, const probability::Probability::BoxResult &boxes, const probability::Probability::Pool &probabilities) const {
    const probability::ObservedBoard::Result &board = position.board;
    responseJson << std::setprecision(18) << ",\"probabilities\":[";
    for (int row = 0; row < board.cells.rows(); ++row)
        for (int col = 0; col < board.cells.cols(); ++col) {
            if (row != 0 || col != 0)
                responseJson << ',';
            responseJson << probability::Probability().mineProbability(boxes, probabilities, board.id(row, col), board, position.basic, position.structure);
        }
    responseJson << ']';
}

void Session::writeMoveDetailsJson(std::ostream &responseJson, const WinRate::Result &result, int moveIndex) const {
    const WinRate::Result::Move &move = result.moves[moveIndex];
    responseJson << ",\"branches\":[";
    bool first = true;
    for (const WinRate::Result::Outcome &branch : result.outcomes.span(move.outcomes)) {
        if (!first) responseJson << ',';
        first = false;
        responseJson << "{\"digit\":" << branch.digit << ",\"value\":" << branch.value << '}';
    }
    responseJson << "],\"history\":[";
    first = true;
    for (int i = move.firstLayer; i != -1; i = result.history[i].next) {
        const WinRate::Result::Layer &layer = result.history[i];
        if (!first) responseJson << ',';
        first = false;
        responseJson << "{\"depth\":" << layer.depth << ",\"value\":" << layer.value << '}';
    }
    responseJson << ']';
}

std::string Session::analyze(const std::vector<FormField> &fields) {
    std::string response;
    const std::string idText = formFieldText(fields, "analysisId");
    if (idText.empty()) {
        std::unique_ptr<Analysis> next;
        if (!createAnalysis(fields, next, response, true))
            return response;
        analysis_.reset(next.release());
    } else {
        int id;
        if (!parseInteger(idText, id) || !analysis_ || id != analysis_->id)
            return error(Error::AnalysisExpired);
    }
    Position::State &position = analysis_->checked.state;
    Position::Pool &positions = analysis_->positions;
    std::ostringstream result;
    result << "{\"ok\":true,\"analysisId\":" << analysis_->id;
    const Position::ProbabilityResult probability = Position().analyzeProbability(position, positions);
    result << ",\"candidateCount\":" << candidateCountJson(probability.totalWays);
    if (formFieldText(fields, "includeProbabilities") == "true")
        writeProbabilitiesJson(result, position, probability.boxes, positions.probabilities);
    const std::string cellText = formFieldText(fields, "cell");
    if (!cellText.empty()) {
        int cell;
        const probability::ObservedBoard::Result &board = position.board;
        if (!parseInteger(cellText, cell) || cell < 0 || cell >= board.cells.rows() * board.cells.cols())
            return error(Error::CellIndex);
        const probability::ObservedBoard::CellState state = board.cells[cell / board.cells.cols()][cell % board.cells.cols()];
        const long double mine = probability::Probability().mineProbability(probability.boxes, positions.probabilities, cell, board, position.basic, position.structure);
        result << std::setprecision(18) << ",\"probability\":" << mine;
        if (state < probability::ObservedBoard::CellState::Hidden || state == probability::ObservedBoard::CellState::ForcedMine) {
            result << ",\"observe\":null";
        } else {
            probability::Observe::Result observed;
            Position().observe(position, probability, positions.probabilities, cell, observed);
            // 保留概率精度；前端只省略原值为 0 的结局，不能按六位小数舍入后的值筛选。
            result << std::setprecision(18) << ",\"observe\":[";
            for (int i = 0; i < 10; ++i) {
                if (i != 0)
                    result << ',';
                result << '"' << observed.probability[i] << '"';
            }
            result << ']';
        }
        if (formFieldText(fields, "risk") == "true") {
            if (state != probability::ObservedBoard::CellState::Hidden || mine == 0.0L) result << ",\"longTermRisk\":null";
            else {
                int prefix, eventLimit;
                if (!parseRisk(fields, prefix, eventLimit, response)) return response;
                LongTermRisk::Result details;
                LongTermRisk().analyze(position, positions, cell, LongTermRisk::Config{prefix, eventLimit}, details);
                result << ",\"longTermRisk\":{\"algorithm\":\"templates\",\"bodyUnion\":" << details.body << ",\"restrictionCounts\":[";
                for (int k = 0; k < (int)details.restrictions.size; ++k) {
                    if (k != 0) result << ',';
                    result << details.restrictions[k];
                }
                result << "]}";
            }
        }
    }
    result << '}';
    return result.str();
}

#ifdef __EMSCRIPTEN__
std::string Session::readNetworkWeights() const {
    return emscripten::val::global("readNetworkWeights")().as<std::string>();
}
#endif

std::string Session::analyzeThrP(const std::string &body, const std::function<void(const std::string &)> &publish) {
    const std::vector<FormField> fields = parseForm(body);
    std::string response;
    int rows, cols, mines;
    std::string cells;
    if (!parseBoard(fields, rows, cols, mines, cells, response))
        return response;
    vector<int> candidates;
    if (!parseCandidates(fields, cells, candidates))
        return error(Error::CellIndex);
    const bool canBrute = ThrP().supportsSize(rows * cols);
    Position::Config positionConfig = config_.position;
    if (!parsePositionConfig(fields, positionConfig))
        return error(Error::SolverOrder);
    int clicks = 0;
    const std::string clicksText = formFieldText(fields, "clicks");
    if (canBrute || !clicksText.empty()) {
        if (!parseInteger(clicksText, clicks) || clicks < 0)
            return error(Error::ThrPClicks);
        if (clicks == 0 && cells.find_first_of("012345678") != std::string::npos)
            return error(Error::ThrPMissingClicks);
    }
    const std::string mask = formFieldText(fields, "playerFlags");
    if (mask.size() != cells.size() || mask.find_first_not_of("01") != std::string::npos)
        return error(Error::PlayerFlags);
    using ScoreMode = thrp::Scoring::Config::Mode;
    ThrP::Config config{.beginner = {200, 10'000'000, 2560, 1'000'000}, .cus = {0, 16, 2560, 1'000'000}, .scoring = ScoreMode::Exponential, .moveOnlyIfProved = formFieldText(fields, "stopAfterProof") == "true",
        .fallback = ThrP::Config::Fallback::NN};
    const bool beginner = ThrP().isBeginner(rows, cols, mines);
    ThrP::Config::Takeover &limits = beginner ? config.beginner : config.cus;
    auto readLimit = [&](const char *key, int &value, int minimum = 1) {
        const std::string text = formFieldText(fields, key);
        return text.empty() || (parseInteger(text, value) && value >= minimum);
    };
    if (!readLimit(beginner ? "candidateLimit" : "cusCandidateLimit", limits.maxLayouts)) return error(Error::ThrPCandidateLimit);
    if (!readLimit(beginner ? "rootMemoryMiB" : "cusRootMemoryMiB", limits.rootMemoryMiB)) return error(Error::ThrPRootMemoryLimit);
    if (!readLimit(beginner ? "minThrPPercent" : "cusMinThrPPercent", limits.minThrPPercent, beginner ? 1 : 0))
        return error(Error::ThrPMinPercent);
    // 旧客户端只发送两组共用的 domLimit。
    const bool hasCusDomLimit = !beginner && !formFieldText(fields, "cusDomLimit").empty();
    if (!readLimit(hasCusDomLimit ? "cusDomLimit" : "domLimit", limits.domLimit)) return error(Error::ThrPDomLimit);
    for (int cell = 0; cell < rows * cols; ++cell)
        if (mask[cell] == '1' && cells[cell] >= '0' && cells[cell] <= '8')
            return error(Error::ThrPFlagOnOpen);
    std::chrono::steady_clock::time_point nextUpdate = std::chrono::steady_clock::now();
    const std::string scoreTable = formFieldText(fields, "scoreTable");
    if (scoreTable == "goal-eff") config.scoring = ScoreMode::GoalEff;
    else if (scoreTable == "ceff" || (scoreTable.empty() && formFieldText(fields, "useCeff") == "true")) config.scoring = ScoreMode::Ceff;
    else if (!scoreTable.empty() && scoreTable != "exponential") return error(Error::ThrPScoreTable);
    const std::string strategyName = formFieldText(fields, "strategy");
    if (!strategyName.empty() && strategyName != "nn" && strategyName != "java") return error(Error::ThrPStrategy);
    if (strategyName == "java") config.fallback = ThrP::Config::Fallback::JavaSafeEff;
    const probability::ObservedBoard::Result board = decodeBoardCells(rows, cols, mines, cells);
    Analysis *root = analysis_.get();
    if (!root || !root->matches(board, positionConfig)) {
        if (!thrpAnalysis_ || !thrpAnalysis_->matches(board, positionConfig))
            thrpAnalysis_.reset(new Analysis(nextAnalysis_++, positionConfig, board));
        root = thrpAnalysis_.get();
    }
    if (root->checked.error != Position::CheckError::None)
        return error(Error::ThrPUnsolvable);
    DynamicBitset playerFlags;
    playerFlags.resize(rows * cols);
    for (int cell = 0; cell < rows * cols; ++cell)
        if (mask[cell] == '1') playerFlags.set(cell);
    Position::State &state = root->checked.state;
    Position::Pool &positions = root->positions;
    // 复盘先按出招前的公开约束识别孤岛。后态仅用于计算实际招法的岛内余击。
    const std::string after = formFieldText(fields, "reviewAfter");
    if (!after.empty() && canBrute) {
        if (after.size() != cells.size() || after.find_first_not_of("012345678?F") != std::string::npos)
            return error(Error::PlayerFlags);
        using Bits = thrp::Cells<8>;
        const thrp::Board::Geometry<8> geometry(rows, cols, mines);
        const Bits all(rows * cols);
        Bits known, safe, shown, flags, nextFlags, opened;
        const Position::ProbabilityResult probability = Position().analyzeProbability(state, positions);
        probability::Probability solver;
        for (int i = 0; i < rows * cols; ++i) {
            if (cells[i] >= '0' && cells[i] <= '8') shown.set(i);
            else {
                const long double risk = solver.mineProbability(probability.boxes, positions.probabilities, i, board, state.basic, state.structure);
                if (risk == 1) known.set(i);
                if (risk == 0) safe.set(i);
                if (after[i] >= '0' && after[i] <= '8') opened.set(i);
            }
            if (mask[i] == '1') flags.set(i);
            if (after[i] == 'F') nextFlags.set(i);
        }
        const Bits hidden = all & ~(known | shown);
        const Bits uncertain = hidden & ~safe;
        Bits islands;
        thrp::IsolatedIsland().forEachClosed(geometry, safe, uncertain, [&](const Bits &island) {
            // 岛内双击可能新付的旗若也能服务岛外，就不能单独结算。
            Bits needed;
            (geometry.neighborsOf(island) & (shown | island)).forEachSetBit([&](int center) {
                const Bits &near = geometry.adjacent()[center];
                if ((near & island).popcount() >= 2) needed |= near & known & ~flags;
            });
            if (!(geometry.neighborsOf(needed) & geometry.neighborsOf(hidden & ~island) & ~known).any())
                islands |= island;
        });
        if (islands.any()) {
            // 岛外视作已揭。岛和相邻双击中心的数字只依赖两圈内已确定的雷。
            const thrp::Board local(rows, cols, known.popcount());
            const Bits revealed = all & ~(known | islands);
            const int before = ThrPDom().minimum(local, known, thrp::BoardState<8>{revealed, flags & (known | islands)});
            const bool played = (islands & (opened | (flags & ~nextFlags))).any();
            std::ostringstream result;
            result << "{\"ok\":true,\"islandBefore\":" << before;
            if (played) {
                const Bits cleared = revealed | (islands & opened);
                const int remaining = ThrPDom().minimum(local, known, thrp::BoardState<8>{cleared, nextFlags & ~cleared});
                result << ",\"islandAfter\":" << remaining;
            } else {
                islands.forEachSetBit([&](int cell) {
                    cells[cell] = '0' + (geometry.adjacent()[cell] & known).popcount();
                });
                result << ",\"clearedCells\":\"" << cells << "\"";
            }
            result << '}';
            return result.str();
        }
    }
    auto progressUpdate = [&](const ThrP::Progress &progress) {
        const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
        if (now < nextUpdate) return;
        nextUpdate = now + std::chrono::milliseconds(100);
        std::ostringstream update;
        update << "{\"progress\":{\"phase\":" << (int)progress.phase
               << ",\"candidateCount\":" << progress.legal << ",\"enumerated\":" << progress.rootAnalyzed
               << ",\"rootAnalyzed\":" << progress.rootAnalyzed << ",\"rootEligible\":" << progress.rootEligible
               << ",\"rootDomCalls\":" << progress.rootDomCalls << ",\"rootNodes\":" << progress.rootNodes
               << ",\"searchDomCalls\":" << progress.searchQueries
               << ",\"domLimit\":" << limits.domLimit << ",\"minThrPPercent\":" << limits.minThrPPercent << "}}";
        publish(update.str());
    };
    const ThrP::Result analysis = ThrP().analyze(state, positions, playerFlags, clicks, candidates, config,
        publish ? std::function<void(const ThrP::Progress &)>(progressUpdate) : nullptr, [&]() -> const thrp::Network::Weights * {
            if (!networkWeights_.values.size) {
                const std::string bytes = readNetworkWeights();
                if (!thrp::Network().load((const unsigned char *)bytes.data(), bytes.size(), networkWeights_)) return nullptr;
            }
            return &networkWeights_;
        });
    if (analysis.engine == ThrP::Result::Engine::WeightsUnavailable) return error(Error::NetworkWeights);
    std::ostringstream result;
    result << std::setprecision(18) << "{\"ok\":true,\"status\":" << (int)analysis.completion
           << ",\"reason\":" << (int)analysis.reason << ",\"engine\":" << (int)analysis.engine
           << ",\"minThrPPercent\":" << limits.minThrPPercent;
    if (analysis.completion == ThrP::Result::Completion::UnsupportedBoard) result << ",\"candidateCount\":" << candidateCountJson(analysis.legal);
    else if (analysis.completion != ThrP::Result::Completion::ProofOnly) result << ",\"candidateCount\":" << analysis.legal;
    const bool scored = analysis.completion == ThrP::Result::Completion::Exact || analysis.completion == ThrP::Result::Completion::QueryLimit;
    const thrp::Strategy::Result &strategy = analysis.strategy;
    const struct Writer {
        std::ostringstream &result;
        const thrp::Strategy::Result &strategy;
        int rows, cols;

        void score(long double score) const {
            if (std::isfinite(score)) result << score;
            else result << "null";
        }

        void distribution(vectorPool<thrp::Strategy::Result::Ratio>::vector distribution) const {
            result << '[';
            for (int i = 0; i < (int)distribution.count; ++i) {
                if (i) result << ',';
                const thrp::Strategy::Result::Ratio &entry = strategy.distributions.data[distribution.offset + i];
                result << '[' << entry.numerator << ',' << entry.denominator << ",[";
                for (int j = 0; j < (int)entry.won.count; ++j) {
                    if (j) result << ',';
                    result << strategy.winsByExtraClicks.data[entry.won.offset + j];
                }
                result << "]," << entry.discarded << ',' << entry.unsearched << ']';
            }
            result << ']';
        }

        void flags(int cell, std::uint8_t changes) const {
            if (!changes) return;
            bool first = true;
            int index = 0;
            forEachAdjacent(cell / cols, cell % cols, rows, cols, [&](int y, int x) {
                if (!(changes & (1U << index++))) return;
                if (!first) result << ',';
                first = false;
                result << y * cols + x;
            });
        }

        void move(const thrp::Move &move) const {
            if (move.kind == thrp::Move::Kind::None) {
                result << "null";
                return;
            }
            result << "{\"kind\":" << (int)move.kind << ",\"cell\":" << move.cell << ",\"addFlags\":[";
            flags(move.cell, move.addFlags);
            result << "],\"removeFlags\":[";
            flags(move.cell, move.removeFlags);
            result << "]}";
        }
    } writer{result, strategy, rows, cols};
    if (scored && analysis.engine != ThrP::Result::Engine::NN) {
        const thrp::Strategy::Result::Evaluation noMove{thrp::Move{}};
        const thrp::Strategy::Result::Evaluation &best = strategy.evaluations.size ? strategy.evaluations[0] : noMove;
        result << ",\"rootEligible\":" << strategy.eligible << ",\"wins\":" << best.won
               << ",\"completedLayouts\":" << best.completed
               << ",\"rootDomCalls\":" << strategy.domCalls << ",\"rootNodes\":" << strategy.nodes
               << ",\"searchDomCalls\":" << strategy.queries << ",\"expectedScore\":";
        writer.score(best.scoreSum / analysis.legal);
        result << ",\"winningThrP\":";
        writer.distribution(best.distribution);
    }
    result << ",\"move\":";
    writer.move(analysis.move());
    result << ",\"moves\":[";
    if (analysis.engine == ThrP::Result::Engine::NN) {
        for (int i = 0; i < (int)analysis.networkMoves.size; ++i) {
            const thrp::Network::Candidate &entry = analysis.networkMoves[i];
            if (i) result << ',';
            result << "{\"move\":";
            writer.move(entry.move);
            result << ",\"score\":";
            writer.score(entry.score);
            result << '}';
        }
        result << "]}";
        return result.str();
    }
    bool firstMove = true;
    for (int i = 0; i < (int)strategy.evaluations.size; ++i) {
        const thrp::Strategy::Result::Evaluation &entry = strategy.evaluations[i];
        if (entry.move.kind == thrp::Move::Kind::None) continue;
        if (!firstMove) result << ',';
        firstMove = false;
        result << "{\"move\":";
        writer.move(entry.move);
        result << ",\"wins\":" << entry.won << ",\"completedLayouts\":" << entry.completed << ",\"score\":";
        if (scored && analysis.engine != ThrP::Result::Engine::JavaSafeEff) writer.score(entry.scoreSum / analysis.legal);
        else result << "null";
        result << ",\"distribution\":";
        writer.distribution(entry.distribution);
        result << '}';
    }
    result << ']';
    result << '}';
    return result.str();
}

bool Session::parseSeed(const std::string &hexText, U128 &seed) const {
    return hexText.size() == 32 &&
           std::from_chars(hexText.data(), hexText.data() + 16, seed.hi, 16).ptr == hexText.data() + 16 &&
           std::from_chars(hexText.data() + 16, hexText.data() + 32, seed.lo, 16).ptr == hexText.data() + 32;
}

void Session::writeSeedJson(std::ostream &responseJson, U128 seed) const {
    responseJson << '"' << std::hex << std::setfill('0') << std::setw(16) << seed.hi
           << std::setw(16) << seed.lo << std::dec << '"';
}

void Session::writeMinefieldJson(std::ostream &responseJson, const Grid<char> &layout) const {
    responseJson << '"';
    const int count = layout.rows() * layout.cols();
    for (int cell = 0; cell < count; ++cell)
        responseJson << (char) ('0' + layout[0][cell]);
    responseJson << '"';
}

std::string Session::generateBoard(const std::vector<FormField> &fields) {
    int rows, cols, mines, first;
    const Error parameters = parseBoardParameters(fields, rows, cols, mines);
    if (parameters != Error::None) return error(parameters);
    if (!parseInteger(formFieldText(fields, "first"), first) || first < 0 || first >= rows * cols)
        return error(Error::CellIndex);
    U128 initial;
    if (!parseSeed(formFieldText(fields, "seed"), initial)) return error(Error::Seed);

    Workspace &workspace = getWorkspace();
    Grid<char> &layout = workspace.layout;
    layout.resize(rows, cols, 0);
    Minefield minefield;
    const U128 seed = minefield.safeSeed(rows * cols, mines, initial, first);
    Random random(seed.lo, seed.hi);
    minefield.generate(layout, mines, random);
    const U128 nextSeed = {random.next(), random.next()};

    std::ostringstream result;
    result << "{\"ok\":true,\"seed\":";
    writeSeedJson(result, seed);
    result << ",\"nextSeed\":";
    writeSeedJson(result, nextSeed);
    result << ",\"minefield\":";
    writeMinefieldJson(result, layout);
    result << '}';
    return result.str();
}

std::string Session::splitBoard(const std::vector<FormField> &fields, U128 seed, double threshold) {
    const bool manual = formFieldText(fields, "manual") == "true";
    const bool replaySeed = manual && (seed.hi >> 40) == 0xeff002;
    if (manual && !replaySeed) seed.lo ^= seed.hi;
    std::unique_ptr<SplitJob> &slot = manual ? replayJob_ : splitJob_;
    const std::string action = formFieldText(fields, "action");
    if (action == "stop") {
        if (slot && slot->id == seed) {
#ifndef __EMSCRIPTEN__
            slot->worker = std::jthread();
#endif
            if (manual) slot.reset();
        }
        return "{\"ok\":true}";
    }
    int capacity;
    const std::string text = formFieldText(fields, "limit");
    char *end;
    const double limit = std::strtod(text.c_str(), &end);
    if (!parseInteger(formFieldText(fields, "capacity"), capacity) || capacity < 1 ||
        end == text.c_str() || *end || !std::isfinite(limit) || limit < 0 || limit > 100 ||
        threshold > 800 || (action != "take" && action != "fill")) return error(Error::EffThreshold);
    if (manual) capacity = 1;
    if (!slot || !(slot->id == seed) || slot->target != threshold) {
        const unsigned long long replay = replaySeed ? seed.hi & 0xffffffffffULL : 0;
        slot.reset(new SplitJob(seed, threshold, capacity, replay));
    }
    SplitJob &job = *slot;
#ifndef __EMSCRIPTEN__
    std::unique_lock<std::mutex> guard(job.mutex);
#endif
    job.limit = limit;
    job.pool.resize(capacity);
    job.waiting = action == "take";
    if (job.failed) return error(Error::Seed);
    const bool take = job.waiting && job.pool.ready(limit);
    job.paused = take;
#ifndef __EMSCRIPTEN__
    if (!take) job.start();
#endif
    std::ostringstream out;
    out << "{\"ok\":true";
    if (take) {
        const Reservoir::Entry entry = job.pool.take();
        out << ",\"seed\":";
        writeSeedJson(out, {entry.root, 0xeff0020000000000ULL | entry.ordinal});
        out << ",\"minefield\":\"";
        for (int i = 0; i < 256; ++i) out << entry.mines.test(i);
        out << "\",\"opening\":[";
        const thrp::Board::Geometry<4> geometry(16, 16, 40);
        thrp::Cells<4> zeros = ~(entry.mines | geometry.neighborsOf(entry.mines)), largest;
        while (zeros.any()) {
            const thrp::Cells<4> region = geometry.takeComponent(zeros).cells;
            if (region.popcount() > largest.popcount()) largest = region;
        }
        bool first = true;
        largest.forEachSetBit([&](int i) {
            if (!first) out << ',';
            out << i;
            first = false;
        });
        out << ']';
    }
    out << ",\"stock\":" << job.pool.size() << ",\"rate\":" << std::setprecision(15) << job.pool.rate()
        << ",\"roots\":" << job.roots.load() << ",\"domCalls\":" << job.calls.load() << '}';
    return out.str();
}

std::string Session::generateEffBoard(const std::vector<FormField> &fields) {
    int rows, cols, mines;
    if (parseBoardParameters(fields, rows, cols, mines) != Error::None)
        return error(Error::BoardParameters);
    const int size = rows * cols;
    // 角上的零格及其邻格占用的安全格最少。
    if (size - mines < (std::min)(rows, 2) * (std::min)(cols, 2))
        return error(Error::BoardRange);

    const std::string input = formFieldText(fields, "znt");
    char *end;
    const double threshold = std::strtod(input.c_str(), &end);
    if (end == input.c_str() || end != input.c_str() + input.size() || !std::isfinite(threshold) || threshold <= 0)
        return error(Error::EffThreshold);

    int domExtraClicks = 0;
    if (formFieldText(fields, "dom") == "true") {
        const std::string level = formFieldText(fields, "difficulty");
        if (level == "beginner" && rows == 9 && cols == 9 && mines == 10) domExtraClicks = 2;
        else if (level == "intermediate" && rows == 16 && cols == 16 && mines == 40) domExtraClicks = 4;
        else if (level == "advanced" && rows == 16 && cols == 30 && mines == 99) domExtraClicks = 9;
    }

    U128 seed;
    if (!parseSeed(formFieldText(fields, "seed"), seed)) return error(Error::Seed);

    if (formFieldText(fields, "split") == "true") {
        if (rows != 16 || cols != 16 || mines != 40) return error(Error::BoardParameters);
        return splitBoard(fields, seed, threshold);
    }
    EffOpening::Result &search = getWorkspace().effBoard;
    EffOpening().find(rows, cols, mines, seed, {threshold, domExtraClicks}, search,
        [](int, std::chrono::steady_clock::duration elapsed) { return elapsed >= std::chrono::milliseconds(60); });

    std::ostringstream result;
    result << "{\"ok\":true,\"attempts\":" << search.attempts << ",\"domCalls\":" << search.domCalls << ",\"nextSeed\":";
    writeSeedJson(result, search.nextSeed);
    if (search.found) {
        result << ",\"seed\":";
        writeSeedJson(result, search.seed);
        result << ",\"minefield\":";
        writeMinefieldJson(result, search.minefield);
        result << ",\"opening\":[";
        for (int index = 0; index < (int)search.opening.size; ++index) {
            if (index != 0) result << ',';
            result << search.opening[index];
        }
        result << ']';
    }
    result << '}';
    return result.str();
}

Session::Error Session::decodeMinefield(const std::string &mines, int rows, int cols, int totalMines, Grid<char> &grid) const {
    if ((int)mines.size() != rows * cols || mines.find_first_not_of("01") != std::string::npos)
        return Error::Minefield;
    grid.resize(rows, cols, 0);
    int count = 0;
    for (int cell = 0; cell < rows * cols; ++cell) {
        grid[0][cell] = mines[cell] - '0';
        count += grid[0][cell];
    }
    return count == totalMines ? Error::None : Error::MineCount;
}

std::string Session::zini(const std::vector<FormField> &fields) {
    int rows, cols, mines;
    const Error parameters = parseBoardParameters(fields, rows, cols, mines);
    if (parameters != Error::None) return error(parameters);
    Grid<char> &grid = getWorkspace().layout;
    const Error minefield = decodeMinefield(formFieldText(fields, "minefield"), rows, cols, mines, grid);
    if (minefield != Error::None) return error(minefield);
    if (rows * cols > thrp::Board::maxCells) return "{\"ok\":true,\"zini\":null}";
    const ThrPDom::Result minimum = ThrPDom().minimum(grid, rows * cols - mines);
    const int clicks = minimum.found() ? minimum.clicks : -1; // 网页协议用 -1 表示超预算。
    return "{\"ok\":true,\"zini\":" + std::to_string(clicks) + '}';
}

std::string Session::playUntilNoSafe(const std::vector<FormField> &fields) {
    std::string response;
    int rows, cols, totalMines;
    std::string cells;
    if (!parseBoard(fields, rows, cols, totalMines, cells, response))
        return response;
    probability::ObservedBoard::Result board = decodeBoardCells(rows, cols, totalMines, cells);
    Position::Config config = config_.position;
    if (!parsePositionConfig(fields, config))
        return error(Error::SolverOrder);
    const std::string mines = formFieldText(fields, "minefield");
    Grid<char> grid;
    const Error minefield = decodeMinefield(mines, rows, cols, board.totalMines, grid);
    if (minefield != Error::None) return error(minefield);
    Game game(grid, probability::ObservedBoard::Result(rows, cols, totalMines), config);
    vector<probability::ObservedBoard::CellId> revealed;
    for (int row = 0; row < rows; ++row)
        for (int col = 0; col < cols; ++col) {
            const probability::ObservedBoard::CellState state = board.cells[row][col];
            if (state == probability::ObservedBoard::CellState::Hidden) continue;
            if (!probability::ObservedBoard().isNumber(state) || probability::ObservedBoard().numberValue(state) != game.number(col, row))
                return error(Error::BoardMismatch);
            revealed.push_back(board.id(row, col));
        }
    game.play(revealed.data, (int)revealed.size);
    game.playUntilNoSafe();
    const probability::ObservedBoard::Result &played = game.position().board;
    std::ostringstream result;
    result << "{\"ok\":true,\"rows\":" << rows << ",\"cols\":" << cols << ",\"mines\":" << totalMines << ",\"minefield\":" << quoteJsonString(mines) << ",\"cells\":" << quoteJsonString(encodeBoardCells(played)) << ",\"lost\":" << (game.state() == Game::State::Lost ? "true" : "false") << ",\"won\":" << (game.state() == Game::State::Won ? "true" : "false");
    const bool includeProbabilities = formFieldText(fields, "includeProbabilities") == "true";
    if (includeProbabilities && game.state() == Game::State::Running) {
        Position::Pool positions;
        Position::State position = Position().analyze(played, positions, config);
        const Position::ProbabilityResult probability = Position().analyzeProbability(position, positions);
        result << ",\"candidateCount\":" << candidateCountJson(probability.totalWays);
        writeProbabilitiesJson(result, position, probability.boxes, positions.probabilities);
    }
    result << '}';
    return result.str();
}

bool Session::startSearch(const std::string &body, std::string &response) {
#ifdef __EMSCRIPTEN__
    stopAnalysis();
#else
    searchWorker_.request_stop();
    if (searchWorker_.joinable()) searchWorker_.join();
#endif
    const std::vector<FormField> fields = parseForm(body);
    std::unique_ptr<Analysis> analysis;
    if (!createAnalysis(fields, analysis, response)) return false;
    vector<probability::ObservedBoard::CellId> targets;
    const std::string cells = formFieldText(fields, "cells");
    if (!parseCandidates(fields, cells, targets)) {
        response = error(Error::CellIndex);
        return false;
    }
    int kept = 0;
    for (int i = 0; i < (int)targets.size; ++i) {
        const int cell = targets[i];
        if (cells[cell] < '0' || cells[cell] > '8') targets[kept++] = cell;
    }
    targets.size = kept;
    Config config = config_;
    if (!parseConfig(fields, config, response)) return false;
#ifdef __EMSCRIPTEN__
    searchTask_.reset(new SearchTask(analysis, config, targets));
    if (searchTask_->result.completion == WinRate::Result::Completion::TargetMine) {
        stopAnalysis();
        response = error(Error::SearchTargetMine);
        return false;
    }
    searchRunning_ = true;
#else
    // 有必雷目标时只可能直接返回全部必安或报错，须在发送事件流响应前完成。
    for (int i = 0; i < (int)targets.size; ++i) {
        if (analysis->mineProbability(targets[i]) != 1.0L) continue;
        SearchTask task(analysis, config, targets);
        task.clear();
        if (task.result.completion == WinRate::Result::Completion::TargetMine) {
            response = error(Error::SearchTargetMine);
            return false;
        }
        const std::lock_guard<std::mutex> lock(searchMutex_);
        searchRunning_ = true;
        searchUpdate_ = searchUpdateJsonPrefix(task);
        return true;
    }
    {
        const std::lock_guard<std::mutex> lock(searchMutex_);
        searchRunning_ = true;
        searchUpdate_ = "{\"ok\":true,\"nodes\":0,\"completedDepth\":0,\"finished\":false,\"safe\":false,\"recommended\":-1,\"moves\":[]";
    }
    searchWorker_ = std::jthread([this, analysis = std::unique_ptr<Analysis>(analysis.release()), config, targets](std::stop_token stop) mutable {
        FloatingPoint().initializeThread();
        SearchTask task(analysis, config, targets);
        auto publish = [&]() {
            const std::string update = searchUpdateJsonPrefix(task);
            const std::lock_guard<std::mutex> lock(searchMutex_);
            searchUpdate_ = update;
        };
        publish();
        constexpr long long nodesPerUpdate = 5000;
        while (task.result.completion == WinRate::Result::Completion::Searching && !task.limitReached() && !stop.stop_requested()) {
            {
                std::unique_lock<std::mutex> lock(searchMutex_);
                if (!searchWake_.wait(lock, stop, [&]() { return searchRunning_; })) break;
            }
            task.step(nodesPerUpdate);
            publish();
        }
        task.clear();
    });
#endif
    return true;
}

std::string Session::searchUpdateJsonPrefix(const SearchTask &task) const {
    const WinRate::Result &result = task.result;
    const bool safe = result.engine == WinRate::Result::Engine::Safe;
    const bool detailed = result.engine == WinRate::Result::Engine::Anytime;
    const vector<WinRate::Result::Move> &moves = result.moves;
    const bool finished = result.completion != WinRate::Result::Completion::Searching;
    std::ostringstream json;
    // 网页协议把空盘面结果也标为 Anytime。
    const WinRate::Result::Engine engine = result.engine == WinRate::Result::Engine::None ? WinRate::Result::Engine::Anytime : result.engine;
    const int recommended = result.recommendedCount != 0 ? moves[result.recommendedFirst].cell : -1;
    json << std::setprecision(18) << "{\"ok\":true,\"engine\":" << (int)engine << ",\"candidateCount\":" << candidateCountJson(task.layouts) << ",\"nodes\":" << result.nodes << ",\"completedDepth\":" << result.completedDepth << ",\"finished\":" << (finished ? "true" : "false") << ",\"limitReached\":" << (task.limitReached() ? "true" : "false") << ",\"safe\":" << (safe ? "true" : "false") << ",\"recommended\":" << recommended << ",\"moves\":[";
    for (int i = 0; i < (int)moves.size; ++i) {
        if (i != 0) json << ',';
        const WinRate::Result::Move &move = moves[i];
        json << "{\"cell\":" << move.cell << ",\"depth\":" << move.depth << ",\"value\":" << move.value;
        if (detailed) writeMoveDetailsJson(json, result, i);
        else json << ",\"history\":[]";
        json << '}';
    }
    json << ']';
    return json.str();
}

#ifdef __EMSCRIPTEN__
std::string Session::advanceSearch() {
    SearchTask &task = *searchTask_;
    constexpr long long batch = 256;
    const std::chrono::steady_clock::time_point end = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
    while (task.result.completion == WinRate::Result::Completion::Searching && !task.limitReached() && searchRunning_) {
        task.step(batch);
        if (std::chrono::steady_clock::now() >= end) break;
    }
    return searchUpdateJsonPrefix(task) + ",\"paused\":" + (!searchRunning_ ? "true" : "false") + '}';
}
#endif

std::string Session::controlSearch(const std::vector<FormField> &fields) {
    int action;
    if (!parseInteger(formFieldText(fields, "action"), action) || (action != (int)SearchAction::Pause && action != (int)SearchAction::Resume))
        return error(Error::SearchAction);
#ifndef __EMSCRIPTEN__
    const std::lock_guard<std::mutex> lock(searchMutex_);
#endif
    searchRunning_ = action == (int)SearchAction::Resume;
#ifndef __EMSCRIPTEN__
    searchWake_.notify_one();
#endif
    return "{\"ok\":true}";
}

void Session::stopAnalysis() {
#ifdef __EMSCRIPTEN__
    if (searchTask_) searchTask_->clear();
    searchTask_.reset();
#else
    searchWorker_.request_stop();
#endif
}

#ifndef __EMSCRIPTEN__
std::string Session::searchUpdate() const {
    const std::lock_guard<std::mutex> lock(searchMutex_);
    // 缓存保存计算结果前缀；暂停状态读取时补齐，控制操作无需等待下一次计算发布。
    return searchUpdate_ + ",\"paused\":" + (!searchRunning_ ? "true" : "false") + '}';
}

#endif

std::string Session::handle(const std::string &path, const std::string &body) {
#ifdef __EMSCRIPTEN__
    if (path == "/api/eff-tick") {
        SplitJob *job = body == "manual" ? replayJob_.get() : splitJob_.get();
        if (!job || job->failed || job->paused || (job->waiting && job->pool.ready(job->limit))) return "0";
        const std::chrono::steady_clock::time_point end = std::chrono::steady_clock::now() + std::chrono::milliseconds(24);
        job->generate([&] { return std::chrono::steady_clock::now() >= end; });
        return "1";
    }
#endif
    if (path == "/api/analyze-thrp")
        return analyzeThrP(body);
#ifdef __EMSCRIPTEN__
    if (path == "/api/anytime-search/update") return advanceSearch();
    if (path == "/api/anytime-search/start") {
        std::string response;
        const bool started = startSearch(body, response);
        return started ? "{\"ok\":true}" : response;
    }
    if (path == "/api/anytime-search/stop") {
        stopAnalysis();
        return "{\"ok\":true}";
    }
#endif
    const std::vector<FormField> fields = parseForm(body);
    if (path == "/api/analyze")
        return analyze(fields);
    if (path == "/api/generate-board")
        return generateBoard(fields);
    if (path == "/api/eff-board")
        return generateEffBoard(fields);
    if (path == "/api/zini")
        return zini(fields);
    if (path == "/api/play-until-no-safe")
        return playUntilNoSafe(fields);
    if (path == "/api/anytime-search/control")
        return controlSearch(fields);
    if (path == "/api/quit") {
        stopped_ = true;
        stopAnalysis();
        return "{\"ok\":true}";
    }
    return error(Error::UnknownEndpoint);
}

} // 命名空间 mss::UI

#ifdef __EMSCRIPTEN__
EMSCRIPTEN_BINDINGS(mss) {
    emscripten::class_<mss::UI::Session>("Session")
        .constructor<>()
        .function("index", &mss::UI::Session::index)
        .function("handle", &mss::UI::Session::handle)
        .function("analyzeThrPStream", emscripten::optional_override([](mss::UI::Session &session, const std::string &body, emscripten::val publish) {
            return session.analyzeThrP(body, [&](const std::string &update) { publish(update); });
        }));
}
#endif
