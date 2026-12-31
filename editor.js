import {isEfficiency} from "./settings.js?t=1798739852";
import {byId} from "./view.js?t=1798739852";
import {neighbors} from "./board.js?t=1798739852";
import {submit} from "./api.js?t=1798739852";

const show = byId("show-dom");
const rows = byId("editor-rows");
const cols = byId("editor-cols");

function preview(board, result) {
    const playerFlags = new Set();
    const skins = new Map();
    for (const move of result.moves ?? []) {
        const {cell, kind, addFlags} = move;
        const skin = kind === "open" ? "dom-open" : "dom-chord";
        skins.set(cell, skins.has(cell) ? "dom-both" : skin);
        if (addFlags) neighbors(cell, board).forEach((id, index) => {
            if (addFlags & (1 << index)) playerFlags.add(id);
        });
    }
    const cells = Array.from(result.numbers, (digit, i) => board.layout[i] === "1" ? "*" : digit);
    return {...board, cells, playerFlags, skins, threeBV: result.threeBV, dom: result.clicks};
}

export function initEditor(render, fail) {
    let board, draft, task;
    async function inspect(next = draft ?? board, enabled = show.checked, commit) {
        draft = next;
        const current = task = submit("editor/inspect", {board:next, showDom:isEfficiency() && enabled});
        let result;
        try {
            result = await current.result;
        } finally {
            if (task === current) draft = null;
        }
        if (task !== current || result.cancelled) return;
        if (commit) commit();
        board = next;
        rows.value = board.rows;
        cols.value = board.cols;
        show.checked = enabled;
        render(preview(board,result));
    }
    function load(next, commit) {
        return inspect(next,Math.min(next.rows,next.cols) <= 16,commit);
    }
    function resize() {
        const r = rows.valueAsNumber, c = cols.valueAsNumber;
        if (!rows.checkValidity() || !cols.checkValidity() || !r || !c) return;
        if (r === board.rows && c === board.cols) return;
        const lines = [];
        for (let y = 0; y < r; ++y)
            lines.push(board.layout.slice(y * board.cols, (y + 1) * board.cols).slice(0, c).padEnd(c, "0"));
        const layout = lines.join("");
        load({rows:r, cols:c, layout, mines:layout.split("1").length - 1}).catch(fail);
    }
    rows.onchange = cols.onchange = resize;
    show.onchange = () => inspect().catch(fail);
    function toggle(cell, right) {
        if (right) return;
        const source = draft ?? board;
        const bit = source.layout[cell] === "0" ? "1" : "0";
        const next = {...source, layout:source.layout.slice(0, cell) + bit + source.layout.slice(cell + 1),
            mines:source.mines + (bit === "1" ? 1 : -1)};
        inspect(next).catch(fail);
    }
    byId("clear-board").onclick = () => {
        inspect({rows:board.rows, cols:board.cols, mines:0, layout:"0".repeat(board.rows * board.cols)}).catch(fail);
    };
    return {load, toggle, inspect, leave() { task?.cancel(); }};
}
