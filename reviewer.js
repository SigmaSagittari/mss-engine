import {byId,textElement,updateText} from "./view.js?t=1798739852";
import {request,submit} from "./api.js?t=1798739852";
import {tr} from "./i18n.js?t=1798739852";
import {isBeginner,thrConfig,winConfig} from "./config.js?t=1798739852";
import {isProbabilityScore} from "./results.js?t=1798739852";
import {isEfficiency} from "./settings.js?t=1798739852";
import {candidates,moveLabel,resetSelection} from "./candidates.js?t=1798739852";
import {bookmark,parseReplay} from "./replay_import.js?t=1798739852";
import {follow} from "./track.js?t=1798739852";

const get = name => byId("review-"+name);
const colors = {Great:"#5c8bb0",Best:"#81b64c",Good:"#96af8b",Inaccurate:"#f7c631",
    Mistake:"#e58f2a",Blunder:"#ca3431",Opening:"#45596d",Unknown:"#96a0ae",Pending:"#d1d8e1"};
const title = grade => ["Opening","Unknown","Pending"].includes(grade) ? tr("review"+grade) : grade;

export function initReviewer(host) {
    bookmark();
    let epoch = 0, view = 0, index = 0, target = 0, frame, game, fragment, timer;
    let ratings = [], counts = {}, dirty, running, scoring, paused, redraw;
    let lastDraw = -100, shownEnd;
    const safe = item => item?.hasSafe && item.playedSafe;
    const first = i => ratings[i]?.start ?? i;
    const after = i => ratings[first(i)]?.end ?? i+1;
    function adjacent(i, delta) {
        return delta > 0 ? after(i) : first(i-1);
    }
    const track = get("track");
    function stop() {
        clearInterval(timer);
        timer = null;
        get("play").textContent = "▶";
    }
    function leave() {
        paused = true;
        clearTimeout(redraw);
        redraw = null;
        scoring?.cancel();
        ++view;
        target = index;
        stop();
        get("error").hidden = true;
    }
    function legend() {
        const list = get("legend");
        let index = 0;
        for (const [grade,color] of Object.entries(colors)) {
            let item = list.children[index++];
            if (!item) {
                item = document.createElement("span");
                item.style.setProperty("--grade",color);
                item.append(document.createElement("bdi"));
                if (grade === "Blunder") item.append(textElement("button","?","help-icon"));
                list.append(item);
            }
            item.hidden = !counts[grade] && ["Opening","Unknown","Pending"].includes(grade);
            updateText(item.firstChild,title(grade)+" "+(counts[grade] || 0));
            if (grade === "Blunder") {
                item.lastChild.hidden = isEfficiency() && isBeginner(game);
                item.lastChild.title = tr("reviewCaution");
            }
        }
    }
    function gradeBar(i,grade) {
        const bar = track.children[i];
        bar.style.setProperty("--grade",colors[grade]);
        bar.title = (i+1)+" · "+title(grade);
        bar.dataset.grade = grade;
    }
    function draw() {
        if (!frame) return;
        const item = ratings[index];
        shownEnd = item?.end;
        const grade = item?.grade ?? "Pending";
        const label = get("title");
        updateText(label,index === game.length ? tr("gameOver") : title(grade));
        label.style.setProperty("--grade",colors[grade]);
        let action = frame.move ? moveLabel(frame.move,frame) : "";
        const lines = [];
        if (item) {
            if (item.outOfRange) lines.push(tr("thrpOutOfRange"));
            else if (item.engine !== "None") lines.push(item.engine);
            if (item.proved) lines.push(tr("reviewProved"));
            if (item.loss != null) lines.push(tr("loss")+" "+(item.loss === "∞" ? item.loss : item.hasSafe != null || isProbabilityScore(item.scoring) ?
                (item.loss*100).toFixed(3)+"%" : Number(item.loss.toPrecision(5))));
            if (item.hasSafe && !item.playedSafe) lines.push(tr("unsafe"));
            const island = item.island;
            if (island?.kind === "Inside") lines.push("ZiNi · "+tr("reviewIsland",island.before,island.spent,island.after));
            if (island?.kind === "Skipped") lines.push("ZiNi · Skipped "+island.before);
        }
        updateText(get("message"),lines.join(" · "));
        let position = (isEfficiency() ? index : Math.min(index+1,game.length))+" / "+game.length+" · CLS "+frame.clicks;
        if (safe(item)) {
            const end = after(index);
            if (end > index + 1) {
                action = tr("safeRun")+" × "+(end-index);
                position = (index+1)+"–"+end+" / "+game.length+" · CLS "+frame.clicks+"–"+(ratings[end-1].endClicks ?? "…");
            }
        }
        updateText(get("action"),action);
        updateText(get("position"),position);
        get("prev").disabled = !index;
        get("next").disabled = index === game.length;
        candidates(frame,item && {moves:item.candidates,engine:item.engine,scoring:item.scoring,recommended:[0]},item?.hasSafe != null);
        legend();
    }
    async function go(i) {
        if (!game || i < 0 || i > game.length) return;
        const id = ++view;
        target = i = first(i);
        const data = ratings[i] ?? await request("reviewer/frame",{index:i});
        if (view !== id) return;
        if (first(i) !== i) return go(first(i));
        track.children[index]?.removeAttribute("aria-current");
        index = i;
        frame = {...data.board,move:data.move,clicks:data.clicks,playerFlags:new Set(data.board.flags)};
        track.children[index]?.setAttribute("aria-current","true");
        if (index === game.length) stop();
        resetSelection();
        host.render();
        follow(track,index);
    }
    // 快速连续评完多手时只重绘一次当前帧和计数，最后一手立即显示。
    function refresh() {
        redraw = null;
        if (paused || host.mode !== "review") return;
        lastDraw = performance.now();
        if (ratings[index]?.end !== shownEnd) draw();
        else legend();
    }
    async function score(id) {
        const efficiency = isEfficiency();
        const input = {mode:efficiency ? "Efficiency" : "WinRate",config:efficiency ? thrConfig(game) : winConfig()};
        while (!paused && host.mode === "review" && id === epoch && counts.Pending > 0) {
            const i = efficiency ? counts.Pending - 1 : game.length - counts.Pending;
            scoring = submit("reviewer/next",input);
            const item = await scoring.result;
            if (id !== epoch || item.done || item.cancelled) return;
            ratings[i] = item;
            counts.Pending--;
            const merged = safe(item) && safe(ratings[i-1]);
            item.start = merged ? first(i-1) : i;
            ratings[item.start].end = i+1;
            if (merged) track.children[i].hidden = true;
            else counts[item.grade] = (counts[item.grade] ?? 0)+1;
            gradeBar(i,item.grade);
            if (host.mode !== "review" || paused) return;
            if (merged && index === i) await go(first(i));
            if (!counts.Pending) {
                clearTimeout(redraw);
                refresh();
            } else if (!redraw) redraw = setTimeout(refresh,Math.max(0,lastDraw+100-performance.now()));
        }
    }
    function resume() {
        paused = false;
        const id = epoch;
        const previous = running;
        running = Promise.resolve(previous).then(() => {
            if (id === epoch && !paused) return score(id);
        }).catch(error=>{ if (id===epoch) host.fail(error); });
    }
    async function load(input, current = 0, commit) {
        const previous = epoch;
        const source = input === null ? null : await parseReplay(input);
        if (previous !== epoch) return;
        const data = source ? await request("reviewer/load",source) : await request("play/reviewer");
        if (previous !== epoch) return;
        leave();
        const id = ++epoch;
        if (commit) commit();
        dirty = false;
        game = data;
        fragment = (await request("url/encode",{mode:"Reviewer"})).fragment;
        if (id !== epoch) return;
        ratings = [];
        counts = {Pending:game.length};
        track.replaceChildren();
        for (let i=0;i<game.length;i++) {
            const bar = document.createElement("button");
            bar.onclick = () => { stop(); go(i).catch(host.fail); };
            track.append(bar);
            gradeBar(i,"Pending");
        }
        await go(current);
        if (id === epoch) resume();
    }
    function receive(input) {
        host.sequence(() => load(input).catch(()=>{
            get("error").hidden = false;
            get("error").textContent = tr("reviewInvalid");
        }));
    }
    function step(delta) {
        stop();
        go(adjacent(target,delta)).catch(host.fail);
    }
    function toggle() {
        if (timer) return stop();
        if (index === game.length) go(0).catch(host.fail);
        get("play").textContent = "⏸";
        timer = setInterval(()=>go(after(target)).catch(host.fail),700);
    }
    get("prev").onclick = () => step(-1);
    get("next").onclick = () => step(1);
    get("play").onclick = toggle;
    get("browse").onclick = () => get("file").click();
    get("file").onchange = event => {
        const file = event.target.files[0];
        if (file) receive(file);
        event.target.value = "";
    };
    get("replace").onclick = () => {
        leave();
        ++epoch;
        frame = game = fragment = null;
        if (location.hash.startsWith("#review=")) history.replaceState(null,"",location.pathname+location.search);
        host.render();
    };
    document.addEventListener("keydown",event=>{
        if (host.mode !== "review" || !frame || document.querySelector("dialog[open]") || event.target.matches("select")) return;
        if (event.code === "Space") toggle();
        else if (event.key === "ArrowLeft") step(-1);
        else if (event.key === "ArrowRight") step(1);
        else return;
        event.preventDefault();
    });
    for (const type of ["paste","dragover","drop"]) document.addEventListener(type,event=>{
        if (host.mode !== "review" || document.querySelector("dialog[open]")) return;
        event.preventDefault();
        if (type === "dragover") return;
        const transfer = event.clipboardData ?? event.dataTransfer;
        receive(transfer.files[0] ?? transfer.getData("text/plain"));
    });
    return {draw,load,leave,get frame(){return frame;},get index(){return index;},
        invalidate(){dirty = true;},
        get generated(){return game?.generated;},
        enter(){
            if (fragment && dirty) return load(fragment,index);
            host.render();
            if (fragment) {
                follow(track,index);
                resume();
            }
        }};

}
