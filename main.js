import {request} from "./api.js";
import {byId, textElement, updateText} from "./view.js";
import {tr, formatCount} from "./i18n.js";
import {displayBoard} from "./board.js";
import {initSettings, isEfficiency} from "./settings.js";
import {initNewGame} from "./new_game.js";
import {initEditor} from "./editor.js";

import {initAnalysis} from "./analysis.js";
import {initReviewer} from "./reviewer.js";
import {initData} from "./data.js";
import {initTrack} from "./track.js";

const probability = byId("probability-display");
const track = initTrack(seek);
const message = byId("board-message");
let mode = "play", play, edited, epoch = 0;
let startTime = 0, elapsed = 0;
let actions = Promise.resolve();

function notify(text) {
    message.hidden = !text;
    message.textContent = text;
}
function fail(error) {
    if (error.message !== "IllegalAction") notify(tr("requestFailed") + " " + error.message);
}
function sequence(operation) {
    actions = actions.then(operation).catch(fail);
}
function clock() {
    const seconds = (elapsed + (startTime ? performance.now() - startTime : 0)) / 1000;
    updateText(byId("play-time"), seconds.toFixed(1) + " s");
    return seconds;
}
function metrics(items) {
    byId("metrics").replaceChildren(...items.map(([label, value]) => {
        const row = textElement("div", "", "candidate-row");
        row.append(textElement("span", label), textElement("strong", value));
        return row;
    }));
}

const editor = initEditor(state => {
    edited = state;
    if (mode === "editor") render();
}, fail);
const newGame = initNewGame(start, () => play?.seed, fail);

const host = {
    get mode() { return mode; },
    current() {
        if (mode === "play") return play;
        if (mode === "analysis") return analysis.state;
        if (mode === "editor") return edited;
        return review.frame;
    },
    render, fail, sequence
};
const analysis = initAnalysis(host);
const review = initReviewer(host);
initData(host,importState);

function render() {
    const playing = mode === "play", editing = mode === "editor";
    const state = host.current();
    const reviewing = mode === "review";
    const analyzing = mode === "analysis";
    document.querySelector("main").hidden = reviewing && !state;
    byId("review-empty").hidden = !reviewing || !!state;
    byId("review-replace").hidden = !reviewing || !state;
    byId("review-summary").hidden = !reviewing || !state;
    document.querySelector(".review-controls").hidden = !reviewing || !state;
    byId("cell-editor").hidden = !analyzing;
    byId("analysis-button").hidden = !playing && !analyzing;
    byId("analysis-button").disabled = !playing && !analyzing;
    byId("new-game").hidden = reviewing;
    const full = editing && state.mines === state.cells.length;
    byId(mode + "-mode").checked = true;
    byId("editor-mode").disabled = mode === "analysis";
    byId("analysis-mode").disabled = byId("play-mode").disabled = full;
    byId("play-until-no-safe").hidden = !playing;
    byId("play-until-no-safe").disabled = !playing || play.finished;
    byId("history").hidden = !playing;
    byId("editor-controls").hidden = !editing;
    document.querySelector(".board-scroll").hidden = !state;
    byId("play-stats").hidden = !playing;
    byId("review-open").hidden = !playing || !play.finished;
    byId("to-editor").hidden = !playing || !play.finished || !play.generated;
    byId("board-count-row").hidden = !playing || play.finished || !probability.checked || !play.probability;
    byId("board-meta").textContent = "";
    byId("mine-counter").textContent = "";
    const items = [];
    if (playing) {
        byId("board-status").textContent = tr(play.won ? "victory" : play.lost ? "gameOver" : "playBoard");
        byId("mine-counter").textContent = tr("boardDimensions", play.cols, play.rows, play.mines - play.playerFlags.size);
        updateText(byId("play-clicks"), String(play.clicks));
        track(play);
        if (play.probability) byId("board-count").textContent = formatCount(play.probability.totalWays);
        const seconds = clock();
        if (play.finished) {
            const ratio = n => play.clicks ? (100 * n / play.clicks).toFixed(2) + "%" : "—";
            items.push(["3BV", play.solvedThreeBV + "/" + play.threeBV],
                ["3BV/s", seconds ? (play.solvedThreeBV / seconds).toFixed(3) : "—"],
                ["ThrP", ratio(play.solvedThreeBV)], ["ZiNi", play.zini >= 0 ? play.zini : "—"],
                ["ZiNi/CLS", play.zini >= 0 && play.clicks ? (play.zini / play.clicks).toFixed(3) : "—"]);
        }
    } else if (editing) {
        byId("board-status").textContent = tr("editor");
        byId("mine-counter").textContent = tr("boardDimensions", state.cols, state.rows, state.mines);
        items.push(["3BV", state.threeBV]);
        if (state.dom !== undefined && !byId("show-dom").parentElement.hidden) items.push(["DOM", state.dom < 0 ? "—" : state.dom],
            ["ZNT", state.dom > 0 ? (100 * state.threeBV / state.dom).toFixed(2) + "%" : "—"]);
    } else if (state) {
        byId("board-status").textContent = tr(reviewing ? "reviewer" : "analysisDraft");
        byId("board-meta").textContent = tr("boardDimensions",state.cols,state.rows,state.mines);
        if (analyzing) {
            byId("board-count-row").hidden = false;
            byId("board-count").textContent = formatCount(state.probability.totalWays);
            if (!isEfficiency()) items.push(["CLS",state.opens + state.flags.length]);
        } else items.push(["CLS",state.clicks]);
    }
    metrics(items);
    displayBoard(mode,state,editing ? editor.toggle : analyzing ? analysis.activate : playing ? activate : () => {});
    if (playing || analyzing) analysis.draw(state);
    else {
        for (const id of ["analysis-summary","analysis-message","thrp-result","candidate-list","cell-detail"]) byId(id).hidden = true;
        if (reviewing && state) review.draw();
    }
}

async function refreshProbability() {
    if (mode !== "play" || !probability.checked || play.finished) return;
    const id = epoch, current = play;
    const result = await request("play/probability").catch(error => {
        if (epoch === id && play === current) fail(error);
    });
    if (result && epoch === id && play === current && probability.checked) {
        play.probability = result;
        render();
    }
}

function publish(data, fresh) {
    analysis.leave();
    if (mode === "review") review.leave();
    const id = ++epoch;
    const finished = data.state !== "Running";
    if (fresh) startTime = elapsed = 0;
    if (startTime && (finished || !data.clicks)) {
        elapsed += performance.now() - startTime;
        startTime = 0;
    }
    if (!finished && data.clicks && !startTime) startTime = performance.now();
    const cells = data.layout ? Array.from(data.board.cells, (digit, i) => data.layout[i] === "1" ? "*" : digit) : data.board.cells;
    const previous = fresh ? null : play?.probability;
    play = {...data, ...data.board, cells, playerFlags: new Set(data.board.flags),
        lost: data.state === "Lost", won: data.state === "Won", finished, lostCell:data.exploded,
        effOpening: new Set(data.opening), firstMove: !data.cursor};
    if (!data.probability && probability.checked) play.probability = previous;
    mode = "play";
    notify("");
    render();
    if (finished) {
        request("play/result").then(({zini}) => {
            if (id === epoch) {
                play.zini = zini;
                render();
            }
        }).catch(fail);
    } else if (!data.probability) refreshProbability().catch(fail);
}

async function start(path, body) {
    publish(await request(path, {...body, probability:probability.checked}), true);
}
function operate(path, body) {
    return request(path, {...body, probability:probability.checked}).then(data => publish(data, false));
}
function activate(cell, flag) {
    sequence(() => {
        if (mode !== "play" || play.finished) return;
        const hidden = play.cells[cell] === "?";
        if (flag && !hidden) return;
        const kind = flag ? (play.playerFlags.has(cell) ? "unflag" : "flag") : hidden ? "open" : "chord";
        return operate("play/action", {kind, cell});
    });
}

function seek(index, delta = 0) {
    sequence(() => {
        const next = delta ? play.cursor + delta : index;
        if (mode === "play" && next >= 0 && next <= play.length) return operate("play/seek", {cursor: next});
    });
}

byId("play-until-no-safe").onclick = () => sequence(() => operate("play/action", {kind:"playUntilNoSafe"}));

async function change(next, source) {
    ++epoch;
    notify("");
    const previous = mode;
    analysis.leave();
    if (previous === "review") review.leave();
    if (next === "editor") {
        const layout = previous === "play" || !edited ? await request("play/editor") : edited;
        mode = next;
        await editor.load(layout);
    } else if (previous === "editor" && next === "play") {
        newGame.reset();
        await start("editor/play", {});
    } else if (next === "analysis") {
        const board = previous === "review" ? review.frame ?
            await request("reviewer/analysis",{index:review.index}) : await request("play/analysis") :
            await request(previous + "/analysis");
        mode = next;
        await analysis.load(board);
    } else if (next === "review") {
        mode = next;
        if (previous === "play" && play.finished && (!source || source === "play")) await review.fromPlay(play);
        else if (source) await review.load(source);
        else await review.enter();
    } else {
        mode = next;
        render();
        if (play.finished) {
            play.zini = (await request("play/result")).zini;
            render();
        } else await refreshProbability();
    }
}

for (const radio of document.querySelectorAll('[name="workspace"]'))
    radio.onchange = () => sequence(() => change(radio.id.split("-")[0]));
byId("to-editor").onclick = () => sequence(() => change("editor"));
byId("review-open").onclick = () => sequence(() => change("review","play"));
for (const button of document.querySelectorAll("[data-close]"))
    button.onclick = () => button.closest("dialog").close();

document.addEventListener("keydown", event => {
    if (!play || mode !== "play" || document.querySelector("dialog[open]") || event.altKey || event.ctrlKey || event.metaKey) return;
    if (event.target.matches("select, textarea, input:not([type=range],[type=radio])")) return;
    if (event.code === "Space") {
        event.preventDefault();
        if (!event.repeat) newGame.restart(play);
    } else if (["ArrowLeft","ArrowRight"].includes(event.key)) {
        event.preventDefault();
        seek(null, event.key === "ArrowLeft" ? -1 : 1);
    }
});

async function importState({hash,mode:target,source}) {
    if (hash) {
        const data = await request("url/decode",{fragment:hash});
        target = data.mode.toLowerCase();
        source = data.state;
    } else if (target === "analysis") source = await request("analysis/set",source);
    function commit() {
        ++epoch;
        analysis.leave();
        if (mode === "review" && target !== "review") review.leave();
        mode = target;
        notify("");
    }
    if (target === "review") return review.load(source,0,null,commit);
    if (target === "editor") return editor.load(source,commit);
    commit();
    if (target === "play") {
        newGame.reset();
        publish(source,true);
    } else await analysis.load(source);
}
function restore() {
    const hash = location.hash;
    if (hash.startsWith("#review=")) return importState({mode:"review",source:hash});
    if (/^#[pae]/.test(hash)) return importState({hash});
}
async function init() {
    host.info = await request("session/info");
    await initSettings(host.info, changed => {
        if (!play) return;
        if (["environment","shape","solver"].includes(changed)) review.invalidate();
        if (mode === "editor" && ["environment","shape"].includes(changed)) return sequence(editor.inspect);
        if (mode === "review") {
            if (changed === "environment" || changed === "shape" || changed === "solver") sequence(() => review.enter());
            else render();
            return;
        }
        sequence(async () => {
            await analysis.settings(changed);
            if (["shape","environment","probability-display"].includes(changed)) await refreshProbability();
        });
    });
    await start("play/new", {rows:16, cols:30, mines:99});
    window.onhashchange = () => sequence(restore);
    setInterval(() => { if (mode === "play" && startTime) clock(); }, 100);
    await restore();
}
init().catch(fail);
