#include "tools/NN_trainer/composer.h"
#include "tools/NN_trainer/game_play.h"

#include "algo/thrp_engine/dom/dom.h"
#include "core/assert.h"
#include "core/compiler.h"

#include <charconv>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <locale>
#include <sstream>
#include <string_view>
#include <zlib.h>

namespace mss::nn_replay_export {

// 构建依赖及平台选项沿用 NN_trainer/build.sh。链接 core、game、algo 和
// NN_trainer 的 composer.cpp、game_play.cpp、infer_reservoir.cpp 和 zlib，以此文件为入口。
struct ReplayExport {
    using GamePlay = nn_trainer::GamePlay;
    using Move = thrp::Move;
    using ObservedBoard = probability::ObservedBoard;

    // 编号对应 HTML 时间轴的来源图例。
    enum class Source { Opening, Optimal, Endgame, Network };

    U128 parseSeed(std::string_view value) {
        assert_(value.size() == 32, "种子须为 32 位十六进制字符");
        const char *middle = value.data() + 16, *end = middle + 16;
        U128 seed;
        const std::from_chars_result hi = std::from_chars(value.data(), middle, seed.hi, 16);
        const std::from_chars_result lo = std::from_chars(middle, end, seed.lo, 16);
        assert_(hi.ec == std::errc{} && hi.ptr == middle && lo.ec == std::errc{} && lo.ptr == end, "种子格式无效");
        return seed;
    }

    void readLayout(const std::filesystem::path &file, Grid<char> &layout) {
        std::ifstream input(file);
        assert_(input.is_open(), "无法读取雷图");
        for (int cell = 0; cell < 256; ++cell) {
            char value;
            assert_((input >> value) && (value == '0' || value == '1'), "雷图须包含 256 个 0 或 1");
            layout[0][cell] = value - '0';
        }
        char extra;
        assert_(!(input >> extra) && input.eof(), "雷图须恰好包含 256 格");
    }

    void writeFlags(std::ostream &out, const thrp::Board::Neighbors &neighbors, unsigned int mask) {
        out << '[';
        bool comma = false;
        for (int i = 0; i < neighbors.count; ++i) if (mask & (1u << i)) {
            if (comma) out << ',';
            out << neighbors.cells[i];
            comma = true;
        }
        out << ']';
    }

    void writeMove(std::ostream &out, const thrp::Board &board, const Move &move) {
        out << '[' << (int)move.kind << ',' << move.cell;
        if (move.kind == Move::Kind::Chord) {
            const thrp::Board::Neighbors &neighbors = board.neighbors()[move.cell];
            out << ',';
            writeFlags(out, neighbors, move.addFlags);
            out << ',';
            writeFlags(out, neighbors, move.removeFlags);
        }
        out << ']';
    }

    // 只写自上一手以来变化的格子，浏览器不执行任何扫雷规则。
    void writeStep(std::ostream &out, const thrp::Board &board, const GamePlay::Match &match,
                   const Move &move, Source source, char (&previous)[256]) {
        if (source != Source::Opening) out << ',';
        out << '\n' << '[' << (int)source << ',' << match.paid() << ',';
        writeMove(out, board, move);
        out << ",[";
        const Grid<ObservedBoard::CellState> &observed = match.board().cells;
        const DynamicBitset &flags = match.flags();
        bool comma = false;
        for (int cell = 0; cell < 256; ++cell) {
            const ObservedBoard::CellState value = observed[0][cell];
            const char current = flags.test(cell) ? 'F' : ObservedBoard().isNumber(value) ? '0' + ObservedBoard().numberValue(value) : '?';
            if (previous[cell] == current) continue;
            if (comma) out << ',';
            out << cell << ",\"" << current << '"';
            previous[cell] = current;
            comma = true;
        }
        out << ']';
    }

    int remainingDom(const thrp::Board &board, const thrp::Cells<4> &mines, const GamePlay::Match &match) {
        thrp::BoardState<4> state;
        const Grid<ObservedBoard::CellState> &cells = match.board().cells;
        for (int cell = 0; cell < board.cells; ++cell)
            if (ObservedBoard().isNumber(cells[0][cell])) state.revealed.set(cell);
        match.flags().forEachSetBit([&](int cell) { state.flags.set(cell); });
        return ThrPDom().minimum(board, mines, state);
    }

    void reviewCandidates(const thrp::Board &board, const thrp::Cells<4> &mines, const GamePlay::Match &root,
                          GamePlay::Match &trial, const vector<Move> &candidates, vector<int> &lostClicks) {
        const int paidBefore = root.paid(), domBefore = remainingDom(board, mines, root);
        lostClicks.resize(candidates.size);
        GamePlay play;
        for (int i = 0; i < (int)candidates.size; ++i) {
            play.startRollout(trial, root, mines, std::numeric_limits<int>::max(), candidates[i]);
            if (trial.state() == Game::State::Lost) {
                lostClicks[i] = -1; // 踩雷，没有可供比较的续打局面。
                continue;
            }
            const int loss = trial.paid() - paidBefore + remainingDom(board, mines, trial) - domBefore;
            assert_(loss >= 0, "候选的剩余 DOM 降幅超过实际用击");
            lostClicks[i] = loss;
        }
    }

    bool isGamble(const nn_trainer::InferReservoir::Input &input, int chosen) {
        // 第四项特征表示该招揭开的格子是否全部必安。
        return input.features[chosen].scalars[3] == 0.f;
    }

    // 与网页对局统计一致：全开的零区和已揭的孤立数字各计一个已解 3BV。
    int solvedThreeBV(const Grid<char> &layout, const char (&cells)[256]) {
        const thrp::Board::Geometry<4> geometry(16, 16, 40);
        const vector<thrp::Cells<4>> &adjacent = geometry.adjacent();
        thrp::Cells<4> mines, revealed, zeros;
        for (int cell = 0; cell < 256; ++cell) {
            if (layout[0][cell]) mines.set(cell);
            if (cells[cell] >= '0' && cells[cell] <= '8') revealed.set(cell);
        }
        for (int cell = 0; cell < 256; ++cell)
            if (!mines.test(cell) && !(adjacent[cell] & mines).any()) zeros.set(cell);
        int solved = 0;
        thrp::Cells<4> pending = zeros, covered = zeros;
        while (pending.any()) {
            const thrp::Board::Geometry<4>::Component region = geometry.takeComponent(pending);
            covered |= region.neighbors;
            solved += !(region.cells & ~revealed).any();
        }
        return solved + (revealed & ~covered).popcount();
    }

    void writePage(std::ostream &out);
    void writeDocument(const std::filesystem::path &output, std::string_view replay);

    int run(int argc, char **argv) {
        const char *usage = "用法：nn_replay_export --policy <ONNX 或策略 JSON> (--seed <32 位十六进制> | --board <0/1 雷图>) --out <HTML> [--backend cuda|trt]\n";
        if (argc < 2 || (argc == 2 && std::string_view(argv[1]) == "--help")) {
            std::cout << usage;
            return 0;
        }
        std::string_view policyArg, seedArg, boardArg, outArg, backendArg;
        for (int i = 1; i < argc; i += 2) {
            assert_(i + 1 < argc, "命令行选项缺少值");
            const std::string_view name = argv[i], value = argv[i + 1];
            std::string_view *argument = nullptr;
            if (name == "--policy") argument = &policyArg;
            else if (name == "--seed") argument = &seedArg;
            else if (name == "--board") argument = &boardArg;
            else if (name == "--out") argument = &outArg;
            else if (name == "--backend") argument = &backendArg;
            assert_(argument && argument->empty() && !value.empty() && !value.starts_with("--"), "未知或重复的命令行选项，或选项值无效");
            *argument = value;
        }
        assert_(!policyArg.empty() && !outArg.empty() && (seedArg.empty() != boardArg.empty()), usage);
        const std::filesystem::path policyFile(policyArg), output(outArg);
        assert_(policyFile.extension() == ".onnx" || policyFile.extension() == ".json", "策略须为 .onnx 或 .json 文件");
        assert_(output.extension() == ".html", "回放输出须为 .html 文件");
        assert_(backendArg.empty() || backendArg == "cuda" || backendArg == "trt", "推理后端须为 cuda 或 trt");
        const nn_trainer::Policy policy = policyFile.extension() == ".json"
            ? nn_trainer::Policy(nn_trainer::Composer().read(policyFile)) : nn_trainer::Policy(nn_trainer::SingleNet(policyFile));

        Grid<char> layout(16, 16, 0);
        U128 seed;
        if (seedArg.empty()) readLayout(std::filesystem::path(boardArg), layout);
        else {
            seed = parseSeed(seedArg);
            Random random(seed.lo, seed.hi);
            Minefield().generate(layout, 40, random);
        }
        GamePlay play;
        GamePlay::Match match, trial;
        const int bv = play.open(match, layout);
        const ThrPDom::Result dom = ThrPDom().minimum(layout, bv);
        assert_(dom.found() && dom.clicks > 0, "未求得完整雷图的 DOM");
        thrp::Cells<4> mines;
        for (int cell = 0; cell < 256; ++cell) if (layout[0][cell]) mines.set(cell);

        std::ostringstream trace;
        trace.imbue(std::locale::classic());
        trace.exceptions(std::ios::badbit | std::ios::failbit);
        trace << std::setprecision(std::numeric_limits<float>::max_digits10);
        const thrp::Board board(16, 16, 40);
        char cells[256];
        for (char &cell : cells) cell = '?';
        writeStep(trace, board, match, Move(Move::Kind::Open, 0), Source::Opening, cells);
        trace << ']';

        nn_trainer::InferReservoir inference;
        using Inference = nn_trainer::InferReservoir;
        const Inference::Config config(backendArg == "trt" ? Inference::Config::Backend::TensorRT : Inference::Config::Backend::Cuda,
                                       0, 256, 1024, "trt-cache");
        GamePlay::Turn turn;
        Inference::Input input;
        vector<int> lostClicks;
        const std::function<void(const Move &, GamePlay::AutomaticSource)> observe = [&](const Move &move, GamePlay::AutomaticSource source) {
            writeStep(trace, board, match, move, source == GamePlay::AutomaticSource::Endgame ? Source::Endgame : Source::Optimal, cells);
            trace << ']';
        };
        Inference::Pool pool(policy, config);
        try {
            while (play.nextDecision(match, turn, input, observe)) {
                inference.submit(pool, 0, turn.candidates, input, turn.logits);
                int tag;
                assert_(inference.receive(pool, tag) && tag == 0, "回放没有收到本手推理结果");
                reviewCandidates(board, mines, match, trial, turn.candidates, lostClicks);
                const int chosen = play.play(match, turn);
                writeStep(trace, board, match, turn.candidates[chosen], Source::Network, cells);
                trace << ',' << chosen << ",[";
                for (int i = 0; i < (int)turn.candidates.size; ++i) {
                    if (i) trace << ',';
                    trace << '[';
                    writeMove(trace, board, turn.candidates[i]);
                    trace << ',' << turn.logits[i] << ',' << (int)input.alive[i] << ',';
                    if (lostClicks[i] < 0) trace << "null";
                    else trace << lostClicks[i];
                    trace << ']';
                }
                trace << "]," << (isGamble(input, chosen) ? "true]" : "false]");
            }
        } catch (...) {
            inference.close(pool);
            throw;
        }
        inference.close(pool);

        const bool won = match.state() == Game::State::Won;
        assert_(!won || dom.clicks <= match.paid(), "通关点击数低于 DOM");
        std::ostringstream replay;
        replay << "{\"bv\":" << bv << ",\"dom\":" << dom.clicks << ",\"won\":" << (won ? "true" : "false")
               << ",\"solved\":" << (won ? bv : solvedThreeBV(layout, cells)) << ",\"seed\":\"";
        if (!seedArg.empty()) replay << std::hex << std::setfill('0') << std::setw(16) << seed.hi << std::setw(16) << seed.lo << std::dec;
        replay << "\",\"layout\":\"";
        for (int cell = 0; cell < 256; ++cell) replay << char('0' + layout[0][cell]);
        replay << "\",\"steps\":[" << trace.view() << "\n]}";
        assert_((bool)replay, "无法序列化回放数据");
        writeDocument(output, replay.view());
        std::cout << output.string() << '\n';
        return 0;
    }
};

void ReplayExport::writeDocument(const std::filesystem::path &output, std::string_view replay) {
    const uLong inputSize = replay.size();
    uLongf bytes = compressBound(inputSize);
    vector<unsigned char> compressed;
    compressed.resize(bytes);
    assert_(compress2(compressed.data, &bytes, (const Bytef *)replay.data(), inputSize, Z_BEST_COMPRESSION) == Z_OK, "无法压缩回放数据");

    std::ofstream out(output, std::ios::binary | std::ios::trunc);
    assert_(out.is_open(), "无法打开回放输出");
    out << "<!doctype html>\n<html lang=\"zh-CN\"><meta charset=\"utf-8\">\n<script type=\"application/octet-stream\" id=\"replay\">\n";
    constexpr char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (uLongf i = 0; i < bytes; i += 3) {
        const bool second = i + 1 < bytes, third = i + 2 < bytes;
        const unsigned int word = (compressed[i] << 16) | (second ? compressed[i + 1] << 8 : 0) | (third ? compressed[i + 2] : 0);
        out << alphabet[word >> 18] << alphabet[(word >> 12) & 63]
            << (second ? alphabet[(word >> 6) & 63] : '=') << (third ? alphabet[word & 63] : '=');
    }
    out << "\n</script>\n";
    writePage(out);
    out.close();
    assert_((bool)out, "无法写完回放 HTML");
}

void ReplayExport::writePage(std::ostream &out) {
    out << R"HTML(<meta name="viewport" content="width=device-width,initial-scale=1">
<title>ThrP 策略回放</title>
<style>
:root{color-scheme:light;font:14px "Segoe UI","Microsoft YaHei UI",sans-serif;background:#f3f5f8;color:#253044;--muted:#637087;--line:#c8cfda;--accent:#4278df;--tint:#edf2f8}
*{box-sizing:border-box}body{max-width:810px;margin:26px auto;padding:0 18px}h1{font-size:23px;margin:0}button{font:inherit;color:inherit;cursor:pointer}button:focus-visible{outline:2px solid var(--accent);outline-offset:2px}button:disabled{opacity:.45;cursor:default}
header{display:flex;justify-content:space-between;align-items:baseline;gap:9px;flex-wrap:wrap}#seed{color:var(--muted);font:12px ui-monospace,monospace;overflow-wrap:anywhere}#result{color:#25804d}#result.lost{color:#b53737}
dl{display:grid;grid-template-columns:repeat(auto-fit,minmax(86px,1fr));gap:8px;margin:14px 0}dl div{padding:8px 10px;border:1px solid var(--line);border-radius:6px;background:#fff}dt{font-size:11px;color:var(--muted)}dd{margin:3px 0 0;font-size:18px;font-variant-numeric:tabular-nums}
#stage{display:grid;grid-template-columns:minmax(0,440px) minmax(0,1fr);gap:16px;align-items:start}
#replay-board{min-width:0;container-type:inline-size}
.board-scroll{--cell-size:clamp(14px,calc((100cqi - 52px) / 16),27px);display:grid;grid-template:"rows board" " . columns" / 22px max-content;width:max-content;max-width:100%;overflow:auto;padding:8px;border:3px solid;border-color:#fff #808080 #808080 #fff;background:#c0c0c0}
.board{grid-area:board;display:grid;grid-template-columns:repeat(16,var(--cell-size));grid-auto-rows:var(--cell-size);width:max-content;border:4px solid;border-color:#808080 #fff #fff #808080;background:#808080}
.board-coordinates{display:grid;place-items:center;color:#35445a;font-size:11px;font-weight:650;font-variant-numeric:tabular-nums;user-select:none}
#board-row-labels{grid-area:rows;align-self:center;grid-auto-rows:var(--cell-size);padding-inline-end:6px}
#board-column-labels{grid-area:columns;justify-self:center;grid-auto-flow:column;grid-auto-columns:var(--cell-size);padding-block-start:4px}
.cell{position:relative;display:grid;place-items:center;width:var(--cell-size);height:var(--cell-size);padding:0;cursor:default;border:2px solid;border-color:#fff #808080 #808080 #fff;border-radius:0;color:#26364d;background:#c6c6c6;font:700 clamp(9px,calc(var(--cell-size) * .56),18px)/1 Arial,sans-serif;user-select:none;touch-action:manipulation}
.cell.open{border:1px solid #808080}.cell.number-1{color:#0000ff}.cell.number-2{color:#008000}.cell.number-3{color:#ff0000}.cell.number-4{color:#000080}.cell.number-5{color:#800000}.cell.number-6{color:#008080}.cell.number-7{color:#000}.cell.number-8{color:#626262}
.cell.flagged{color:#c23b3b}.cell.mine{color:#253044}.cell.thrp-flag{background:#f8dada;color:#c23b3b}.cell.thrp-unflag::before{content:"×";position:absolute;inset-block-start:0;inset-inline-end:1px;color:#a52525;font-size:12px}.cell.analysis-best{background:#69bf8c;color:#123d25}.cell.selected{outline:2px solid #f1bd45;outline-offset:0;z-index:1}
.thought{min-width:0;border:1px solid var(--line);border-radius:10px;background:#fff;padding:12px}.thought h2{margin:0 0 7px;font-size:15px}.thought p{margin:0 0 8px;color:var(--muted);font-size:12px}.columns,.candidate{display:grid;grid-template-columns:6em minmax(0,1fr) 4.5em;gap:7px;text-align:start;align-items:baseline}.columns{padding:4px 6px;border-bottom:1px solid var(--line);color:var(--muted);font-size:12px;font-weight:650}#rows{max-height:318px;overflow:auto}.candidate{width:100%;min-height:28px;padding:4px 6px;border:0;background:#fff;font-size:13px}.candidate+.candidate{border-top:1px solid var(--line)}.candidate span:nth-child(2){overflow-wrap:anywhere}.candidate span:first-child,.move-result{font-variant-numeric:tabular-nums}.candidate span:first-child{font-weight:650}.candidate:hover,.candidate:focus-visible{background:var(--tint);outline-offset:-2px}.candidate[aria-pressed=true]{background:#e4efff}.candidate.invalid{color:var(--muted)}.move-result{white-space:nowrap}
.track{display:grid;grid-auto-flow:column;grid-auto-columns:minmax(5px,1fr);gap:2px;overflow-x:auto;padding:4px 2px;margin-top:9px}.track button{height:17px;padding:0;border:0;border-radius:2px;background:var(--source)}.track button:hover,.track button[aria-current=true]{outline:1px solid #253044;outline-offset:1px}
.legend{display:flex;flex-wrap:wrap;gap:6px 12px;margin:6px 0;color:var(--muted);font-size:11px}.legend span::before{content:"";display:inline-block;background:var(--source);width:9px;height:9px;border-radius:2px;margin-right:4px}
.controls{display:flex;flex-wrap:wrap;gap:6px;align-items:center;margin:10px 0}.controls button,#clear{padding:5px 9px;border:1px solid var(--line);border-radius:6px;background:#fff}.controls button:enabled:hover,#clear:hover{background:var(--tint);border-color:#93acd2}#step{font-variant-numeric:tabular-nums;color:var(--muted);font-size:12px;margin-left:4px}#clear{margin-bottom:5px;font-size:12px}
@media(max-width:640px){body{margin-top:16px}dl{grid-template-columns:repeat(6,minmax(0,1fr))}dl div{grid-column:span 2}dl div:nth-last-child(-n+2){grid-column:span 3}#stage{grid-template-columns:1fr}#rows{max-height:220px}}
</style>
<header><h1>ThrP 策略回放</h1><span id="result"></span><code id="seed"></code></header>
<dl>
  <div><dt>3BV</dt><dd id="bv"></dd></div>
  <div><dt>DOM</dt><dd id="dom"></dd></div>
  <div title="已解 3BV ÷ 实际点击数"><dt>ThrP</dt><dd id="thrp"></dd></div>
  <div><dt>Clicks used</dt><dd id="clicks"></dd></div>
  <div title="通关时 DOM ÷ 实际点击数"><dt>DOM / clicks used</dt><dd id="ratio"></dd></div>
</dl>
<main id="stage">
  <section id="replay-board" aria-label="回放盘面">
    <div class="board-scroll">
      <div id="board-row-labels" class="board-coordinates" aria-hidden="true"></div>
      <div class="board" id="board"></div>
      <div id="board-column-labels" class="board-coordinates" aria-hidden="true"></div>
    </div>
    <div class="track" id="track" aria-label="回放进度"></div>
    <div class="legend" id="legend"></div>
    <div class="controls">
      <button id="prev" type="button">上一步</button><button id="play" type="button">播放</button>
      <button id="next" type="button">下一步</button><button id="end" type="button">结局</button>
      <span id="step" aria-live="polite"></span>
    </div>
  </section>
  <aside id="thought" class="thought" hidden>
    <h2>神经网络思考</h2>
    <p id="candidateCount"></p><button id="clear" type="button" hidden></button>
    <div class="columns"><span>评分</span><span>招法</span><span>状态</span></div>
    <div id="rows"></div>
  </aside>
</main>
<script type="module">
const get = id => document.getElementById(id);
let data;
try {
    const compressed = Uint8Array.from(atob(get('replay').textContent), byte => byte.charCodeAt(0));
    const decoded = new Blob([compressed]).stream().pipeThrough(new DecompressionStream('deflate'));
    data = await new Response(decoded).json();
} catch (error) {
    get('result').textContent = '无法解压回放数据';
    get('result').classList.add('lost');
    throw error;
}
const {steps, won, bv, dom, solved, seed, layout} = data;
const clicks = steps.at(-1)[1];
const sources = ['开局', '已证明最优', '残局', '神经网络', '神经网络赌博'];
const colors = ['#45596d', '#14783c', '#6c4b80', 'hsl(355 72% 40%)', 'hsl(216 72% 40%)'];
const moveSource = step => step[0] === 3 && step[6] ? 4 : step[0];
function scoreGap(candidates) {
    let first = -Infinity, second = -Infinity;
    for (const [, score, alive] of candidates) {
        if (!alive) continue;
        if (score > first) { second = first; first = score; }
        else if (score > second) second = score;
    }
    return second === -Infinity ? Infinity : first - second;
}
const rowLabel = row => String.fromCharCode(65 + row);
const coordinate = cell => rowLabel(cell >> 4) + ((cell & 15) + 1);
const label = ([kind, target, add = [], remove = []]) => {
    const flags = [...add, ...remove].map(coordinate);
    if (kind === 3) return `${flags.length ? `R-${flags.join('-')}/` : ''}C-${coordinate(target)}`;
    return `${kind === 2 ? 'R' : 'L'}-${coordinate(target)}`;
};
get('bv').textContent = bv;
get('dom').textContent = dom;
get('thrp').textContent = `${(100 * solved / clicks).toFixed(2)}%`;
get('clicks').textContent = clicks;
get('ratio').textContent = won ? (dom / clicks).toFixed(4) : '—';
get('result').textContent = won ? '胜利' : '踩雷';
get('result').classList.toggle('lost', !won);
get('seed').textContent = seed;

const frames = [Array(256).fill('?')];
const segments = [];
const board = get('board'), rows = get('rows'), track = get('track');
for (let index = 0; index < 16; ++index) {
    const row = document.createElement('span'), column = document.createElement('span');
    row.textContent = rowLabel(index);
    column.textContent = index + 1;
    get('board-row-labels').append(row);
    get('board-column-labels').append(column);
}
const squares = frames[0].map((_, cell) => {
    const square = document.createElement('button');
    square.type = 'button';
    square.dataset.cell = cell;
    square.tabIndex = -1;
    board.append(square);
    return square;
});
steps.forEach((step, index) => {
    const [, , move, changes, , candidates] = step;
    const source = moveSource(step);
    const gap = source >= 3 ? scoreGap(candidates) : Infinity;
    const color = source >= 3 ? `hsl(${source === 4 ? 216 : 355} 72% ${40 + 42 * Math.exp(-gap)}%)` : colors[source];
    const margin = Number.isFinite(gap) ? ` · 前两名分差 ${Number(gap.toPrecision(4))}` : '';
    const cells = frames[index].slice();
    for (let i = 0; i < changes.length; i += 2) cells[changes[i]] = changes[i + 1];
    frames.push(cells);
    const segment = document.createElement('button');
    segment.type = 'button';
    segment.style.setProperty('--source', color);
    segment.title = `第 ${index + 1} 手 · ${sources[source]} · ${label(move)}${margin}`;
    segment.setAttribute('aria-label', segment.title);
    segment.addEventListener('click', () => seek(index));
    track.append(segment);
    segments.push(segment);
});
for (let source = 0; source < sources.length; ++source) {
    if (!steps.some(step => moveSource(step) === source)) continue;
    const key = document.createElement('span');
    key.style.setProperty('--source', colors[source]);
    key.textContent = sources[source];
    if (source >= 3) key.title = '存活候选的前两名分差越小，颜色越浅';
    get('legend').append(key);
}

let current = 0, selected = -1, hovered = -1, filter = -1, timer = null;
function drawBoard() {
    const step = steps[current];
    const move = step?.[5]?.[hovered >= 0 ? hovered : selected]?.[0] ?? step?.[2];
    const [kind, target, add = [], remove = []] = move ?? [];
    const showMines = !won && current === steps.length;
    frames[current].forEach((value, cell) => {
        const square = squares[cell];
        const mine = showMines && layout[cell] === '1';
        const isOpen = value >= '0' && value <= '8';
        const addsFlag = add.includes(cell);
        const removesFlag = remove.includes(cell) || (kind === 2 && cell === target);
        square.className = 'cell';
        square.classList.toggle('open', isOpen);
        if (isOpen && value !== '0') square.classList.add(`number-${value}`);
        square.classList.toggle('mine', mine);
        square.classList.toggle('flagged', value === 'F');
        square.classList.toggle('analysis-best', cell === target && kind !== 2);
        square.classList.toggle('thrp-flag', addsFlag);
        square.classList.toggle('thrp-unflag', removesFlag);
        square.classList.toggle('selected', cell === filter);
        square.textContent = mine ? '✹' : value === 'F' || addsFlag ? '⚑' : isOpen && value !== '0' ? value : '';
        square.title = coordinate(cell);
        square.setAttribute('aria-label', `${coordinate(cell)} ${mine ? '地雷' : value === 'F' ? '旗' : isOpen ? value : '未揭'}`);
    });
}

function drawCandidates() {
    const step = steps[current];
    const candidates = step?.[5];
    get('thought').hidden = !candidates;
    rows.replaceChildren();
    if (!candidates) return;
    const visible = candidates.map((_, index) => index).filter(index => filter < 0 || candidates[index][0][1] === filter);
    visible.sort((a, b) => candidates[b][2] - candidates[a][2] || candidates[b][1] - candidates[a][1] || a - b);
    if (!visible.includes(selected)) selected = visible.includes(step[4]) ? step[4] : visible[0];
    get('candidateCount').textContent = `${visible.length} 个候选 · ${visible.filter(index => candidates[index][2]).length} 个存活`;
    const clear = get('clear');
    clear.hidden = filter < 0;
    clear.textContent = filter < 0 ? '' : `清除 ${coordinate(filter)} 筛选`;
    for (const index of visible) {
        const [move, score, alive, lostClicks] = candidates[index];
        const row = document.createElement('button');
        row.type = 'button';
        row.className = alive ? 'candidate' : 'candidate invalid';
        row.dataset.index = index;
        row.setAttribute('aria-pressed', index === selected);
        const status = lostClicks === null ? '踩雷' : `亏 ${lostClicks} 击`;
        for (const text of [Number(score.toPrecision(8)).toString(), label(move), status]) {
            const span = document.createElement('span');
            span.textContent = text;
            row.append(span);
        }
        row.lastChild.className = 'move-result';
        rows.append(row);
    }
    rows.scrollTop = 0;
}

function render(index) {
    current = index;
    selected = hovered = filter = -1;
    drawCandidates();
    drawBoard();
    const step = steps[index];
    const paid = steps[index - 1]?.[1] ?? 0;
    const position = `${index} / ${steps.length} 手 · ${paid} / ${clicks} 击`;
    const status = step ? `${sources[moveSource(step)]} ${label(step[2])}` : won ? '胜利' : '踩雷';
    get('step').textContent = `${position} · ${status}`;
    get('prev').disabled = index === 0;
    get('next').disabled = get('end').disabled = index === steps.length;
    get('play').textContent = timer === null ? '播放' : '暂停';
    segments.forEach((segment, i) => {
        if (i === index) segment.setAttribute('aria-current', 'true');
        else segment.removeAttribute('aria-current');
    });
}

function seek(index) {
    clearInterval(timer);
    timer = null;
    render(Math.max(0, Math.min(index, steps.length)));
}

function togglePlay() {
    if (timer !== null) { seek(current); return; }
    timer = setInterval(() => {
        if (current + 1 === steps.length) seek(steps.length);
        else render(current + 1);
    }, 480);
    render(current === steps.length ? 0 : current);
}

function filterAt(cell) {
    filter = cell;
    hovered = selected = -1;
    drawCandidates();
    drawBoard();
}

rows.addEventListener('pointerover', event => {
    const row = event.target.closest('button[data-index]');
    hovered = row ? Number(row.dataset.index) : -1;
    drawBoard();
});
rows.addEventListener('pointerleave', () => { hovered = -1; drawBoard(); });
rows.addEventListener('click', event => {
    const row = event.target.closest('button[data-index]');
    if (!row) return;
    selected = Number(row.dataset.index);
    for (const candidate of rows.children) candidate.setAttribute('aria-pressed', candidate === row);
    drawBoard();
});
board.addEventListener('click', event => {
    const square = event.target.closest('[data-cell]');
    const cell = Number(square?.dataset.cell);
    if (filter === cell) filterAt(-1);
    else if (steps[current]?.[5]?.some(([move]) => move[1] === cell)) filterAt(cell);
});
get('clear').onclick = () => filterAt(-1);
get('prev').onclick = () => seek(current - 1);
get('next').onclick = () => seek(current + 1);
get('end').onclick = () => seek(steps.length);
get('play').onclick = togglePlay;
document.addEventListener('keydown', event => {
    if (event.key === 'ArrowLeft' || event.key === 'ArrowRight') {
        event.preventDefault();
        if (event.key === 'ArrowLeft') get('prev').click();
        else get('next').click();
    }
});
render(1);
</script>
</html>
)HTML";
}

} // 命名空间 mss::nn_replay_export

int main(int argc, char **argv) {
    mss::FloatingPoint().initializeThread();
    try {
        return mss::nn_replay_export::ReplayExport().run(argc, argv);
    } catch (const std::exception &error) {
        mss::assert_(false, error.what());
    }
    __builtin_unreachable();
}
