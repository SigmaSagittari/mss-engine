import {byId,textElement} from "./view.js";
import {request,interrupt} from "./api.js";
import {tr} from "./i18n.js";
import {isBeginner,thrConfig,winConfig} from "./config.js";
import {isProbabilityScore} from "./results.js";
import {isEfficiency} from "./settings.js";
import {candidates,moveLabel,resetSelection} from "./candidates.js";
import {bookmark,parseReplay} from "./replay_import.js";
import {follow} from "./track.js";

const get = name => byId("review-"+name);
const colors = {Great:"#5c8bb0",Best:"#81b64c",Good:"#96af8b",Inaccurate:"#f7c631",
    Mistake:"#e58f2a",Blunder:"#ca3431",Opening:"#45596d",Unknown:"#96a0ae",Pending:"#d1d8e1"};
const title = grade => ["Opening","Unknown","Pending"].includes(grade) ? tr("review"+grade) : grade;

export function initReviewer(host) {
    bookmark();
    let epoch = 0, view = 0, index = 0, target = 0, frame, game, fragment, timer;
    let ratings = [], counts = {}, origin, dirty, running, paused;
    const unsupported = () => isEfficiency() && !game.efficiencySupported;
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
        if (running === epoch) interrupt();
        ++view;
        stop();
        get("error").hidden = true;
    }
    function legend() {
        if (unsupported()) {
            get("legend").replaceChildren();
            return;
        }
        const items = [];
        for (const [grade,color] of Object.entries(colors)) {
            if (!counts[grade] && ["Opening","Unknown","Pending"].includes(grade)) continue;
            const item = textElement("span",title(grade)+" "+(counts[grade] || 0));
            item.style.setProperty("--grade",color);
            if (grade === "Blunder" && !(isEfficiency() && isBeginner(game))) {
                const help = textElement("button","?","help-icon");
                help.title = tr("reviewCaution");
                item.append(help);
            }
            items.push(item);
        }
        get("legend").replaceChildren(...items);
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
        const grade = item?.grade ?? (unsupported() ? "Unknown" : "Pending");
        const label = get("title");
        label.textContent = index === game.length ? tr("gameOver") : title(grade);
        label.style.setProperty("--grade",colors[grade]);
        get("action").textContent = frame.move ? moveLabel(frame.move,frame) : "";
        const lines = unsupported() ? [tr("reviewUnsupported")] : [];
        if (item) {
            lines.push(item.engine);
            if (item.proved) lines.push(tr("reviewProved"));
            if (item.loss != null) lines.push(tr("loss")+" "+(item.loss === "∞" ? item.loss : item.hasSafe != null || isProbabilityScore(item.scoring) ?
                (item.loss*100).toFixed(3)+"%" : Number(item.loss.toPrecision(5))));
            if (item.hasSafe && !item.playedSafe) lines.push(tr("unsafe"));
            const island = item.island;
            if (island?.kind === "Inside") lines.push("ZiNi · "+tr("reviewIsland",island.before,island.spent,island.after));
            if (island?.kind === "Skipped") lines.push("ZiNi · Skipped "+island.before);
        }
        get("message").textContent = lines.join(" · ");
        get("position").textContent = (isEfficiency() ? index : Math.min(index+1,game.length))+" / "+game.length+" · CLS "+frame.clicks;
        if (safe(item)) {
            const end = after(index);
            if (end > index + 1) {
                get("action").textContent = tr("safeRun")+" × "+(end-index);
                get("position").textContent = (index+1)+"–"+end+" / "+game.length+" · CLS "+frame.clicks+"–"+(ratings[end-1].endClicks ?? "…");
            }
        }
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
    async function score(id) {
        const efficiency = isEfficiency();
        const input = {mode:efficiency ? "Efficiency" : "WinRate",config:efficiency ? thrConfig(game,host.info) : winConfig()};
        while (!paused && host.mode === "review" && id === epoch && counts.Pending > 0) {
            const i = efficiency ? counts.Pending - 1 : game.length - counts.Pending;
            const item = await request("reviewer/next",input);
            if (id !== epoch || item.done) return;
            if (item.cancelled) continue;
            ratings[i] = item;
            counts.Pending--;
            const merged = safe(item) && safe(ratings[i-1]);
            item.start = merged ? first(i-1) : i;
            ratings[item.start].end = i+1;
            if (merged) track.children[i].hidden = true;
            else counts[item.grade] = (counts[item.grade] ?? 0)+1;
            gradeBar(i,item.grade);
            const end = safe(item) ? i+1 : i;
            if (host.mode !== "review") return;
            if (merged && index === i) await go(first(i));
            else if (first(i) === index || first(end-1) === index) draw();
            else legend();
        }
    }
    function resume() {
        paused = false;
        if (unsupported() || running === epoch) return;
        const id = running = epoch;
        score(id).catch(error=>{ if (id===epoch) host.fail(error); }).finally(()=>{
            if (running === id) running = null;
        });
    }
    async function load(input, current = 0, sourcePlay = null, commit) {
        const previous = epoch;
        const source = input === "play" ? null : await parseReplay(input);
        if (previous !== epoch) return;
        const data = source ? await request("reviewer/load",source) : await request("play/reviewer");
        if (previous !== epoch) return;
        leave();
        const id = ++epoch;
        if (commit) commit();
        origin = sourcePlay;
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
            gradeBar(i,unsupported() ? "Unknown" : "Pending");
        }
        await go(current);
        if (id === epoch) resume();
    }
    function receive(input) {
        load(input).catch(()=>{
            get("error").hidden = false;
            get("error").textContent = tr("reviewInvalid");
        });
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
        origin = frame = game = fragment = null;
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
        fromPlay(play){return origin === play ? this.enter() : load("play",0,play);},
        enter(){
            if (fragment && dirty) return load(fragment,index,origin);
            host.render();
            if (fragment) {
                follow(track,index);
                resume();
            }
        }};

}
