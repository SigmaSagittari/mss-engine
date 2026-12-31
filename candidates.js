import {byId, textElement, updateText} from "./view.js?t=1798739852";
import {tr} from "./i18n.js?t=1798739852";
import {cellCoordinate, neighbors, drawViewport} from "./board.js?t=1798739852";
import {formatPercent, formatWeightedScore, isProbabilityScore, distribution} from "./results.js?t=1798739852";

const rows = byId("candidate-rows");
let task, chosen, hovered, filter, entries = [], board, result, win;

export function moveLabel(move, state) {
    const cell = cellCoordinate(move.cell, state);
    if (move.kind !== "chord") return "L-" + cell;
    const flags = neighbors(move.cell,state).filter((_,i) => (move.addFlags | move.removeFlags) & (1 << i));
    return flags.map(id => "R-" + cellCoordinate(id,state) + "/").join("") + "C-" + cell;
}

function normalize(m, index) {
    const move = m.move ?? {cell:m.cell,kind:"open"};
    const mask = bits => bits ? neighbors(move.cell,board).filter((_,i) => bits & (1 << i)) : [];
    const preview = {...move,addFlags:mask(move.addFlags),removeFlags:mask(move.removeFlags)};
    const key = moveLabel(move,board);
    const value = m.score ?? m.value ?? m.safety ?? (m.wins != null ? m.wins / result.layouts : null);
    let title = "—", text = "", detail = "";
    if (value != null) {
        if (win || isProbabilityScore(result.scoring)) {
            title = formatPercent(value);
            text = (value * 100).toFixed(1) + "%";
            if (win) detail = m.depth != null ? tr("moveDepth",m.depth) : result.engine === "BruteForce" ? tr("exact") : "";
        } else if (result.engine === "Network") {
            title = value.toFixed(5);
            text = value.toFixed(1);
        } else {
            title = formatWeightedScore(value);
            text = formatWeightedScore(value,true);
            if (m.reachedUpperBound) detail = tr("exact");
        }
    } else if (result.engine === "Safe") title = tr("guaranteedSafe");
    return {move,preview,key,index,value,title,text,detail,raw:m};
}

export function activeMove() {
    const key = hovered ?? chosen;
    return key ? entries.find(e => e.key === key)?.index ?? -1 : -1;
}

function paintPreview() {
    if (!board) return;
    const index = activeMove();
    if (!win) task?.selectDetail(index);
    const item = entries.find(e => e.index === index) ??
        entries.find(e => e.index === result?.recommended[0]);
    board.preview = item?.preview;
    board.best = result?.engine === "Safe" && !chosen && !hovered ? new Set(entries.map(e=>e.move.cell)) : null;
    const details = byId("thrp-result-details");
    if (item?.raw.distribution) {
        details.hidden = false;
        distribution(result,item.raw);
    } else if (!result?.searching || !item) details.hidden = true;
    drawViewport(true);
}

function list() {
    const visible = filter == null ? entries : entries.filter(e => e.move.cell === filter ||
        e.preview.addFlags.includes(filter) || e.preview.removeFlags.includes(filter));
    byId("candidate-list").hidden = !visible.length;
    rows.classList.toggle("winrate",!!result && win);
    const heading = rows.firstElementChild.firstElementChild;
    updateText(heading,tr(result?.engine === "LowRisk" ? "safeChance" : result?.engine === "Network" ? "networkScore" : "score"));
    // 一批候选只读取一次选区，避免逐行更新时反复触发布局。
    const {anchorNode,focusNode} = getSelection();
    function write(element,text) {
        if (element.contains(anchorNode) || element.contains(focusNode)) updateText(element,text);
        else if (element.textContent !== text) element.textContent = text;
    }
    visible.forEach((item, i) => {
        let button = rows.children[i+1];
        if (!button) {
            button = document.createElement("button");
            button.append(textElement("span",""),textElement("span",""),textElement("span",""));
            rows.append(button);
        }
        button.dataset.key = item.key;
        button.setAttribute("aria-pressed",String(chosen === item.key));
        write(button.children[0],item.title);
        write(button.children[1],item.key);
        button.children[2].hidden = !win;
        write(button.children[2],item.detail);
    });
    while (rows.children.length > visible.length+1) rows.lastChild.remove();
}

export function filterAt(cell) {
    filter = filter === cell ? null : cell;
    chosen = hovered = null;
    list();
    paintPreview();
}
export function resetSelection() { chosen = hovered = filter = null; }
export function candidates(state, data, winRate, handle) {
    task = handle;
    win = winRate;
    board = state;
    result = data;
    entries = data ? data.moves.map(normalize).sort((a,b) => b.value - a.value) : [];
    if (state) state.scores = new Map(entries.filter(e=>e.move.kind==="open" && e.text).map(e=>[e.move.cell,e]));
    list();
    paintPreview();
}
rows.onmouseover = event => {
    const key = event.target.closest("button")?.dataset.key;
    if (key !== hovered) { hovered = key; paintPreview(); }
};
rows.onmouseleave = () => { hovered = null; paintPreview(); };
rows.onclick = event => {
    const key = event.target.closest("button")?.dataset.key;
    if (!key) return;
    chosen = chosen === key ? null : key;
    list();
    paintPreview();
};
