import {request,submit} from "./api.js?t=1798739852";
import {byId, textElement, updateText} from "./view.js?t=1798739852";
import {tr, formatCount} from "./i18n.js?t=1798739852";
import {displayBoard} from "./board.js?t=1798739852";
import {initSettings, isEfficiency, syncScoring} from "./settings.js?t=1798739852";
import {initNewGame} from "./new_game.js?t=1798739852";
import {initEditor} from "./editor.js?t=1798739852";

import {initAnalysis} from "./analysis.js?t=1798739852";
import {initReviewer} from "./reviewer.js?t=1798739852";
import {initData} from "./data.js?t=1798739852";
import {initTrack} from "./track.js?t=1798739852";

const probability = byId("probability-display");
const track = initTrack(seek);
const message = byId("board-message");
let probabilityTask, resultTask, seekTask;
let mode = "play", play, edited, epoch = 0;
let startTime = 0, elapsed = 0;
let actions = Promise.resolve();

function notify(text) {
    message.hidden = !text;
    message.textContent = text;
}
function fail(error) {
    if (error.message === "ModelUnavailable") notify(tr("modelUnavailable"));
    else if (error.message !== "IllegalAction") notify(tr("requestFailed") + " " + error.message);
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
const newGame = initNewGame(start, fail);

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
    syncScoring(state);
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
    byId("new-game").hidden = !playing;
    byId(mode + "-mode").checked = true;
    byId("send-to").hidden = analyzing || !state;
    byId("send-play").hidden = playing;
    byId("send-play").disabled = editing ? state.mines === state.cells.length : !state?.move;
    byId("send-analysis").hidden = editing;
    byId("send-editor").hidden = editing;
    byId("send-editor").disabled = reviewing && !review.generated;
    byId("send-review").hidden = !playing;
    byId("send-review").disabled = !play.finished;
    byId("play-until-no-safe").hidden = !playing;
    byId("play-until-no-safe").disabled = !playing || play.finished;
    byId("history").hidden = !playing;
    byId("editor-controls").hidden = !editing;
    document.querySelector(".board-scroll").hidden = !state;
    byId("play-stats").hidden = !playing;
    byId("board-count-row").hidden = playing ? play.finished || !probability.checked : !analyzing;
    byId("board-meta").textContent = "";
    byId("mine-counter").textContent = "";
    const items = [];
    if (playing) {
        byId("board-status").textContent = tr(play.won ? "victory" : play.lost ? "gameOver" : "playBoard");
        byId("mine-counter").textContent = tr("boardDimensions", play.cols, play.rows, play.mines - play.playerFlags.size);
        updateText(byId("play-clicks"), String(play.clicks));
        track(play);
        if (probability.checked) updateText(byId("board-count"),play.probability ? formatCount(play.probability.totalWays) : "…");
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
            updateText(byId("board-count"),state.probability ? formatCount(state.probability.totalWays) : "…");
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
    const currentTask = probabilityTask = submit("play/probability");
    const result = await currentTask.result.catch(error => {
        if (epoch === id && play === current) fail(error);
    });
    if (currentTask === probabilityTask && result && !result.cancelled && epoch === id && play === current && probability.checked) {
        play.probability = result;
        render();
    }
}

function publish(data, fresh) {
    enter("play");
    analysis.resetPlay();
    const id = epoch;
    const finished = data.state !== "Running";
    if (fresh) startTime = elapsed = 0;
    if (startTime && (finished || !data.clicks)) {
        elapsed += performance.now() - startTime;
        startTime = 0;
    }
    if (!finished && data.clicks && !startTime) startTime = performance.now();
    const cells = data.layout ? Array.from(data.board.cells, (digit, i) => data.layout[i] === "1" ? "*" : digit) : data.board.cells;
    const previous = !fresh && play?.cells === cells ? play.probability : null;
    play = {...data, ...data.board, cells, playerFlags: new Set(data.board.flags),
        lost: data.state === "Lost", won: data.state === "Won", finished, lostCell:data.exploded,
        effOpening: new Set(data.opening), firstMove: !data.cursor};
    if (!data.probability && probability.checked) play.probability = previous;
    render();
    if (finished) {
        resultTask = submit("play/result");
        resultTask.result.then(({zini,cancelled}) => {
            if (!cancelled && id === epoch) {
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
    return request(path, {...body, probability:probability.checked}).then(data => {
        if (!data.cancelled) publish(data, false);
    });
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
    if (delta) {
        sequence(async () => {
            const next = play.cursor + delta;
            if (mode === "play" && next >= 0 && next <= play.length) await operate("play/seek", {cursor:next});
        });
        return;
    }
    const current = seekTask = submit("play/seek", {cursor:index,probability:probability.checked});
    sequence(async () => {
        const data = await current.result;
        if (current === seekTask && !data.cancelled && mode === "play") publish(data,false);
    });
}

byId("play-until-no-safe").onclick = () => sequence(() => operate("play/action", {kind:"playUntilNoSafe"}));

function enter(next) {
    if (mode === "play" && next !== mode) {
        probabilityTask?.cancel();
        resultTask?.cancel();
        seekTask?.cancel();
    }
    if (mode === "editor") editor.leave();
    ++epoch;
    notify("");
    analysis.leave();
    if (mode === "review") review.leave();
    mode = next;
}

async function change(next) {
    if (next === mode) return;
    if (next === "editor" && !edited)
        return importState({mode:next,source:{rows:9,cols:9,mines:0,layout:"0".repeat(81)}});
    if (next === "analysis" && !analysis.state)
        return importState({mode:next,source:{rows:9,cols:9,mines:10,cells:"?".repeat(81),flags:[],opens:0}});
    enter(next);
    if (next === "review") return review.enter();
    if (next === "analysis") analysis.refresh().catch(fail);
    render();
    if (next === "play") {
        if (!play.finished) refreshProbability().catch(fail);
        else if (play.zini == null) {
            resultTask = submit("play/result");
            const result = await resultTask.result;
            if (result.cancelled) return;
            play.zini = result.zini;
            render();
        }
    }
}

async function send(target) {
    const occupied = {play:play.generated || play.length,analysis:analysis.state,editor:edited,review:review.frame};
    const random = mode === "play" && target === "editor" && !play.generated;
    const prompt = occupied[target] ? tr("replaceBoard",byId("send-"+target).textContent) : "";
    if (random || prompt) {
        const note = random ? tr("randomEditor",play.cols,play.rows,play.mines) : "";
        if (!confirm([note,prompt].filter(Boolean).join("\n"))) return;
    }
    const from = mode === "review" ? "reviewer" : mode;
    const body = mode === "review" ? {index:review.index} : {};
    if (mode === "review") review.leave();
    if (target === "review") return openPage(target,null);
    if (target === "play") body.probability = probability.checked;
    const data = await request(from + "/" + target,body);
    await openPage(target,data);
}

for (const radio of document.querySelectorAll('[name="workspace"]')) {
    const target = radio.id.split("-")[0];
    radio.onchange = () => {
        sequence(() => change(target));
    };
    const button = byId("send-"+target);
    button.onclick = () => {
        const source = mode;
        sequence(() => {
            if (mode === source && !button.disabled && !button.hidden && !byId("send-to").hidden) return send(target);
        });
    };
}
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
    return openPage(target,source);
}
function openPage(target,source) {
    const commit = () => enter(target);
    if (target === "review") return review.load(source,0,commit);
    if (target === "editor") return editor.load(source,commit);
    if (target === "play") {
        newGame.reset();
        publish(source,true);
    } else {
        commit();
        return analysis.load(source);
    }
}
function restore() {
    const hash = location.hash;
    if (hash.startsWith("#review=")) return importState({mode:"review",source:hash});
    if (/^#[pae]/.test(hash)) return importState({hash});
}
async function init() {
    host.info = await request("session/info");
    initSettings(host.info, changed => {
        if (!play) return;
        sequence(async () => {
            const reset = changed === "environment" || changed === "solver";
            if (reset) review.invalidate();
            analysis.settings(changed);
            if (edited && changed === "environment") await editor.inspect();
            if (mode === "review" && reset) return review.enter();
            if (changed === "probability-display" && !probability.checked) probabilityTask?.cancel();
            else if (changed === "environment" || changed === "probability-display") refreshProbability().catch(fail);
        });
    });
    await start("play/new", {rows:16, cols:30, mines:99});
    window.onhashchange = () => {
        sequence(restore);
    };
    setInterval(() => { if (mode === "play" && startTime) clock(); }, 100);
    await restore();
}
init().catch(fail);
