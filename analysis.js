import {byId, updateText} from "./view.js?t=1798423853";
import {tr, formatCount} from "./i18n.js?t=1798423853";
import {request,interrupt,interruptible} from "./api.js?t=1798423853";
import {riskSettings, winConfig, thrConfig} from "./config.js?t=1798423853";
import {isEfficiency, displayAggressiveness} from "./settings.js?t=1798423853";
import {cellButton, hoveredCell, drawViewport} from "./board.js?t=1798423853";
import {activeMove, candidates, filterAt, resetSelection} from "./candidates.js?t=1798423853";
import {renderDetail} from "./results.js?t=1798423853";

const button = byId("analysis-button");
const clicksUsed = byId("opens");
const keys = [...document.querySelectorAll(".edit-keys button")];
const conflicts = {BasicConflict:"conflictBasic",MineCountConflict:"conflictMine",ComponentConflict:"conflictComponent"};

export function initAnalysis(host) {
    let state, brush, detail, job, revision = 0;
    const searches = {play:{}, analysis:{}};
    const type = () => isEfficiency() ? "thrp" : "winrate";
    function cancel(all = true) {
        const tasks = searches.analysis;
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
        if (job) {
            interrupt();
            job.more = true;
            job = null;
        }
        resetSelection();
    }
    function draw(board) {
        const tasks = searches[host.mode];
        const current = tasks[type()];
        const result = current?.result;
        displayAggressiveness(result?.lambda);
        const check = state?.probability?.checkError;
        const editing = host.mode === "analysis";
        const active = editing || host.mode === "play" && !board?.finished;
        button.disabled = !active || !!(editing && check);
        button.textContent = tr(job ? "pauseSearch" : current?.more ? "resumeSearch" : "startAnalysis");
        byId("analysis-summary").hidden = !result || result.engine === "None";
        byId("thrp-result").hidden = !result || result.engine === "None" || current.path === "winrate";
        byId("thrp-calculate-details").hidden = result?.engine !== "MoveProof";
        const message = byId("analysis-message");
        message.textContent = editing && check ? tr(conflicts[check]) : result?.eligibleLayouts != null && !Number(result.eligibleLayouts) ?
            tr("unreachable") : result?.outOfRange ? tr("thrpOutOfRange") :
            result?.engine === "None" ? tr("thrpNoMove") : job && !result ? tr("startingSearch") : "";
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
        candidates(board,result,current?.path === "winrate");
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
        const current = () => searches[task.mode][task.path] === task;
        const win = task.path === "winrate";
        const selected = () => host.mode === "analysis" ? state?.selected ?? -1 : -1;
        while (job === task) {
            const start = performance.now();
            const amount = Math.min(interruptible ? Number.MAX_SAFE_INTEGER : win ? 500 : 256,task.left);
            const previous = task.result;
            const elapsed = task.ms;
            const publish = (data, sampled = performance.now()) => {
                if (!current()) return;
                task.ms = elapsed + sampled-start;
                task.result = data;
                if (host.mode === task.mode) draw(host.current());
            };
            const next = task.result ? await request("analysis/"+task.path+"/advance",
                {play:task.input.play, [win ? "nodeBudget" : "queryBudget"]:amount},publish,
                win ? selected : activeMove) :
                await request("analysis/"+task.path+"/start",task.input);
            if (!current()) return;
            if (next.cancelled) {
                task.more = true;
                if (job !== task && host.mode === task.mode) draw(host.current());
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
        const tasks = searches[host.mode];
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
        const config = win ? winConfig() : thrConfig(board);
        const limit = win ? byId("policy-node-budget").valueAsNumber : config.exact.queryLimit || Infinity;
        const task = {path,mode:host.mode,input:{config,play:host.mode === "play"},left:limit < 0 ? Infinity : limit,ms:0};
        if (proof) task.input.requested = [proof.cell];
        tasks[path] = job = task;
        resetSelection();
        draw(board);
        await advance(task);
    }
    function failed(error) {
        job = null;
        if (searches[host.mode]) draw(host.current());
        host.fail(error);
    }
    button.onclick = () => search().catch(failed);
    byId("thrp-calculate-details").onclick = () => search(searches[host.mode].thrp.result.moves[0].move).catch(failed);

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
        renderDetail(state,detail,searches.analysis.winrate?.result);
    }
    async function load(board, keep = false, selected = -1) {
        const id = ++revision;
        cancel(!keep);
        if (!keep || detail?.cell !== selected) detail = null;
        if (!keep && selected < 0) {
            brush = null;
            for (const key of keys) key.setAttribute("aria-pressed","false");
        }
        const probability = keep ? state.probability : await request("analysis/probability");
        if (id !== revision) return;
        state = {...board,board,probability,selected,get brush(){return brush;},playerFlags:new Set(board.flags),
            candidates:new Set(board.candidates)};
        if (!keep || document.activeElement !== clicksUsed || board.flags.length !== Number(clicksUsed.min))
            clicksUsed.value = board.opens + board.flags.length;
        clicksUsed.min = board.flags.length;
        host.render();
        if (host.mode === "analysis" && selected >= 0 && !detail) await select(selected);
    }
    function edit(cell, value, targets = [cell]) {
        host.sequence(async () => {
            if (host.mode !== "analysis") return;
            const patch = {};
            if (value === "opens") patch.opens = cell;
            else if (value === "flag" || value === "G") {
                const flags = value === "flag";
                let marked;
                for (const id of targets) {
                    if (flags && /[0-8]/.test(state.cells[id])) continue;
                    marked ??= new Set(flags ? state.playerFlags : state.candidates);
                    if (!marked.delete(id)) marked.add(id);
                }
                if (!marked) return;
                patch[flags ? "flags" : "candidates"] = [...marked];
            } else patch.changes = Array.from(targets, cell => ({cell,value}));
            cancel(!!(patch.changes || patch.candidates));
            try {
                const next = await request("analysis/edit",patch);
                await load(next,!patch.changes,value==="opens" ? state.selected : cell);
            } catch (error) {
                host.render();
                throw error;
            }
        });
    }
    function activate(cell,right,stroke) {
        if (right) return isEfficiency() && edit(cell,"flag");
        const value = stroke?.brush ?? brush;
        if (value) return edit(cell,value,stroke?.targets);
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
    function settings(changed) {
        if (changed === "environment" || changed === "solver") leave();
        if (changed === "solver") {
            searches.play = {};
            searches.analysis = {};
        }
        if (keys.some(key => key.hidden && key.dataset.value === brush)) {
            brush = null;
            for (const key of keys) key.setAttribute("aria-pressed","false");
        }
        host.render();
    }
    return {load,draw,leave,activate,settings,get state(){return state;},resetPlay(){ searches.play = {}; }};
}
