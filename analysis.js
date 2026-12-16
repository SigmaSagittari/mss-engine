import {byId, updateText} from "./view.js";
import {tr, formatCount} from "./i18n.js";
import {request,interrupt,interruptible} from "./api.js";
import {riskSettings, winConfig, thrConfig} from "./config.js";
import {isEfficiency} from "./settings.js";
import {cellButton, hoveredCell, drawViewport} from "./board.js";
import {activeMove, candidates, filterAt, resetSelection} from "./candidates.js";
import {renderDetail} from "./results.js";

const button = byId("analysis-button");
const clicksUsed = byId("opens");
const keys = [...document.querySelectorAll(".edit-keys button")];
const conflicts = {BasicConflict:"conflictBasic",MineCountConflict:"conflictMine",ComponentConflict:"conflictComponent"};

export function initAnalysis(host) {
    let state, brush, detail, job, revision = 0;
    const tasks = {};
    const type = () => isEfficiency() ? "thrp" : "winrate";
    function cancel(all = true) {
        if (job && (all || job.path === "thrp")) {
            interrupt();
            job = null;
        }
        delete tasks.thrp;
        if (all) delete tasks.winrate;
        resetSelection();
    }
    function leave() {
        ++revision;
        cancel();
        detail = brush = null;
        for (const key of keys) key.setAttribute("aria-pressed","false");
        renderDetail(null,null);
    }
    function draw(board) {
        const current = tasks[type()];
        const result = current?.result;
        const check = state?.probability?.checkError;
        const editing = host.mode === "analysis";
        const active = editing || host.mode === "play" && !board?.finished;
        button.disabled = !active || !!(editing && check);
        button.textContent = tr(job ? "pauseSearch" : current?.more ? "resumeSearch" : "startAnalysis");
        byId("analysis-summary").hidden = !result;
        byId("thrp-result").hidden = !result || result.win;
        byId("thrp-calculate-details").hidden = result?.engine !== "MoveProof";
        const message = byId("analysis-message");
        message.textContent = editing && check ? tr(conflicts[check]) : result?.eligibleLayouts != null && !Number(result.eligibleLayouts) ?
            tr("unreachable") : result?.engine === "None" ? tr("thrpNoMove") : job && !result ? tr("startingSearch") : "";
        message.hidden = !message.textContent;
        if (result) {
            const {engine,kind,nodes,queries,completedDepth,totalLayouts,eligibleLayouts} = result;
            const status = job ? "searching" : current.more ? "searchPaused" : null;
            updateText(byId("search-status"),[engine,kind,result.source,status && tr(status)].filter(Boolean).join(" · "));
            const count = nodes ?? queries;
            updateText(byId("search-count"),count != null ? tr("nodeCount",formatCount(count)) : "");
            updateText(byId("search-speed"), job && count && current.ms ? formatCount(Math.round(count*1000/current.ms))+"/s" : "");
            updateText(byId("search-depth"),completedDepth != null ? tr("completedDepth",completedDepth) :
                totalLayouts != null ? tr("eligibleLayouts",eligibleLayouts,totalLayouts) : "");
        }
        candidates(board,result);
        renderDetail(board,editing ? detail : null,tasks.winrate?.result);
    }

    async function advance(task) {
        if (task.running) return;
        task.running = true;
        try {
            await run(task);
        } finally {
            task.running = false;
        }
    }
    async function run(task) {
        const win = task.path === "winrate";
        const selected = () => host.mode === "analysis" ? state?.selected ?? -1 : -1;
        while (job === task) {
            const start = performance.now();
            const amount = Math.min(interruptible ? Number.MAX_SAFE_INTEGER : win ? 500 : 256,task.left);
            const previous = task.result;
            const elapsed = task.ms;
            const publish = (data, sampled = performance.now()) => {
                if (tasks[task.path] !== task) return;
                task.ms = elapsed + sampled-start;
                task.result = {...data,win,minimum:task.input.config.exact?.minThrP?.numerator};
                draw(host.current());
            };
            const next = task.result ? await request("analysis/"+task.path+"/advance",
                win ? {nodeBudget:amount} : {queryBudget:amount},publish,
                win ? selected : activeMove) :
                await request("analysis/"+task.path+"/start",task.input);
            if (tasks[task.path] !== task) return;
            if (next.cancelled) {
                task.more = true;
                if (job !== task) draw(host.current());
                continue;
            }
            if (previous) {
                const counter = win ? "nodes" : "queries";
                task.left -= Number(next[counter]) - Number(previous[counter]);
            }
            task.more = next.searching && task.left > 0;
            if (!task.more && job === task) job = null;
            publish(next);
            if (!task.more || job !== task) return;
        }
    }
    async function search(proof) {
        const path = type();
        if (job) {
            interrupt();
            job.more = true;
            job = null;
            draw(host.current());
            return;
        }
        if (!proof && tasks[path]?.more) {
            job = tasks[path];
            draw(host.current());
            return advance(job);
        }
        const board = host.current();
        const win = path === "winrate";
        const config = win ? winConfig() : thrConfig(board,host.info);
        const limit = win ? byId("policy-node-budget").valueAsNumber : config.exact.queryLimit || Infinity;
        const task = {path,input:{config},left:limit < 0 ? Infinity : limit,ms:0};
        if (proof) task.input.requested = [proof.cell];
        tasks[path] = job = task;
        resetSelection();
        draw(board);
        if (host.mode === "play") await request("play/analysis");
        if (job === task) await advance(task);
    }
    function failed(error) {
        job = null;
        draw(host.current());
        host.fail(error);
    }
    button.onclick = () => search().catch(failed);
    byId("thrp-calculate-details").onclick = () => search(tasks.thrp.result.moves[0].move).catch(failed);

    async function select(cell) {
        state.selected = cell;
        drawViewport(true);
        if (cell < 0 || /[0-8]/.test(state.cells[cell]) || state.probability?.checkError) {
            detail = null;
            renderDetail(state,null);
            return;
        }
        const id = revision;
        const response = await request("analysis/cell",{cell,risk:riskSettings()});
        if (revision !== id || state.selected !== cell) return;
        detail = response;
        renderDetail(state,detail,tasks.winrate?.result);
    }
    async function load(board, keep = false, selected = -1) {
        const id = ++revision;
        cancel(!keep);
        if (!keep || detail?.cell !== selected) detail = null;
        const probability = keep ? state.probability : await request("analysis/probability");
        if (id !== revision) return;
        state = {...board,board,probability,selected,playerFlags:new Set(board.flags),
            candidates:new Set(board.candidates)};
        if (!keep || document.activeElement !== clicksUsed || board.flags.length !== Number(clicksUsed.min))
            clicksUsed.value = board.opens + board.flags.length;
        clicksUsed.min = board.flags.length;
        host.render();
        if (selected >= 0 && !detail) await select(selected);
    }
    function edit(cell, value) {
        host.sequence(async () => {
            if (host.mode !== "analysis") return;
            const patch = {};
            if (value === "opens") patch.opens = cell;
            else if (value === "flag") {
                if (/[0-8]/.test(state.cells[cell])) return;
                const list = state.flags;
                patch.flags = list.includes(cell) ? list.filter(id=>id!==cell) : [...list,cell];
            } else if (value === "G") {
                const marked = new Set(state.candidates);
                if (!marked.delete(cell)) marked.add(cell);
                patch.candidates = [...marked];
            } else patch.changes = [{cell,value}];
            cancel(!!(patch.changes || patch.candidates));
            const next = await request("analysis/edit",patch);
            await load(next,!patch.changes,value==="opens" ? state.selected : cell);
        });
    }
    function activate(cell,right) {
        if (right) return isEfficiency() && edit(cell,"flag");
        if (brush) return edit(cell,brush);
        filterAt(cell);
        select(state.selected === cell ? -1 : cell).catch(host.fail);
    }
    for (const key of keys) key.onclick = () => {
        brush = brush === key.dataset.value ? null : key.dataset.value;
        for (const item of keys) item.setAttribute("aria-pressed",String(item.dataset.value===brush));
    };
    clicksUsed.onchange = () => {
        if (clicksUsed.value && clicksUsed.checkValidity()) edit(clicksUsed.valueAsNumber - state.flags.length,"opens");
        else clicksUsed.value = state.opens + state.flags.length;
    };
    document.addEventListener("keydown",event=>{
        if (host.mode !== "analysis" || !state || event.ctrlKey || event.altKey || event.metaKey ||
            document.querySelector("dialog[open]") || event.target.matches("input:not([type=radio]),select,textarea")) return;
        const key = event.key.toUpperCase();
        const value = key === "H" ? "?" : key === "F" ? "flag" : key;
        if (keys.some(item => !item.hidden && item.dataset.value === value)) {
            const cell = event.target.matches(".cell") ? state.selected : hoveredCell >= 0 ? hoveredCell : state.selected;
            if (cell >= 0 && !(key === "F" && event.repeat)) edit(cell,value);
        } else if (event.key.startsWith("Arrow")) {
            event.preventDefault();
            const cell = state.selected >= 0 ? state.selected : Math.max(0,hoveredCell);
            const x = cell % state.cols;
            const next = cell + ({ArrowUp:-state.cols,ArrowDown:state.cols,ArrowLeft:x ? -1 : 0,ArrowRight:x+1<state.cols?1:0})[event.key];
            if (next>=0 && next<state.cells.length) {
                resetSelection();
                draw(state);
                select(next).catch(host.fail);
                cellButton(next).focus();
            }
        }
    });
    return {load,draw,leave,activate,get state(){return state;},settings(changed){
        if (changed === "environment" || changed === "shape") {
            if (job) interrupt();
            job = null;
            resetSelection();
            if (keys.some(key => key.hidden && key.dataset.value === brush)) {
                brush = null;
                for (const key of keys) key.setAttribute("aria-pressed","false");
            }
        } else if (changed === "solver") cancel();
        if (host.mode === "analysis" && changed === "shape") return load(state.board,false,state.selected);
        if (changed === "shape") cancel();
        host.render();
    }};
}
