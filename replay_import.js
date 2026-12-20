import {byId} from "./view.js";
async function encode(record) {
    const bytes = new Blob([JSON.stringify(record)]).stream().pipeThrough(new CompressionStream("deflate"));
    const data = new Uint8Array(await new Response(bytes).arrayBuffer());
    let binary = "";
    for (const byte of data) binary += String.fromCharCode(byte);
    return "MSS1." + btoa(binary).replaceAll("+","-").replaceAll("/","_").replace(/=+$/, "");
}
async function decode(encoded) {
    if (encoded.length > 12000000) throw new Error("Replay too large");
    const bytes = Uint8Array.from(atob(encoded.replaceAll("-", "+").replaceAll("_", "/")), c => c.charCodeAt(0));
    const stream = new Blob([bytes]).stream().pipeThrough(new DecompressionStream("deflate"));
    const reader = stream.getReader(), chunks = [];
    let length = 0;
    for (;;) {
        const { done, value } = await reader.read();
        if (done) break;
        length += value.length;
        if (length > 24000000) {
            await reader.cancel();
            throw new Error("Replay too large");
        }
        chunks.push(value);
    }
    return JSON.parse(await new Blob(chunks).text());
}
async function capture() {
    const fail = reason => { throw new Error(reason); };
    const here = location.href;
    const id = location.pathname.match(/\/game\/(\d+)\/?$/)?.[1];
    const board = document.querySelector("#CellsBlock");
    if (location.hostname !== "minesweeper.online" || !id || !board ||
        !document.querySelector("#replay_play_btn")?.offsetWidth || document.querySelector("#CellsBlock_g2")?.offsetWidth)
        fail("Open a finished WoM replay and pause playback.");
    const selector = ".cell[data-x][data-y]";
    const nodes = [...board.querySelectorAll(selector)];
    const cols = 1 + Math.max(...nodes.map(n=>+n.dataset.x)), rows = 1 + Math.max(...nodes.map(n=>+n.dataset.y));
    if (nodes.length !== cols*rows || !["9x9","16x16","30x16"].includes(cols+"x"+rows)) fail("Standard replays only.");
    const count = document.querySelector("#clicks_info")?.textContent.match(/\d+/g)?.reduce((a,b)=>a+Number(b),0);
    if (count < 2 || !count || count > 2048) fail("Replay click count unavailable.");
    const signal = AbortSignal.timeout(20000);
    const response = await fetch(here,{mode:"same-origin",redirect:"error",signal});
    if (!response.ok) fail("Replay unavailable.");
    const html = await response.text();
    const frame = document.createElement("iframe");
    frame.hidden = true;
    document.body.append(frame);
    const win = frame.contentWindow, doc = win.document;
    const clicks = new Set();
    let observer;
    try {
        doc.open();
        const proto = win.Array.prototype, push = proto.push;
        let wakeClicks, mismatch = false;
        const waitFor = (check,waitingForClicks=false) => new Promise((resolve,reject)=>{
            const timeout = () => reject(new Error(mismatch ? "Mine layout mismatch." : "Replay loading timed out."));
            if (signal.aborted) return timeout();
            const update = () => {
                if (!check()) return;
                observer.disconnect();
                signal.removeEventListener("abort",timeout);
                resolve();
            };
            if (waitingForClicks) wakeClicks = update;
            observer = new MutationObserver(update);
            observer.observe(doc,{childList:true,subtree:true,attributes:true,attributeFilter:["class"]});
            signal.addEventListener("abort",timeout,{once:true});
            update();
        });
        proto.push = function(...items) {
            const before = clicks.size;
            for (const item of items) if (item?.touchCells != null && "x" in item && "y" in item) clicks.add(item);
            const length = push.apply(this,items);
            if (before<count && clicks.size>=count) wakeClicks?.();
            return length;
        };
        try {
            doc.write(html);
            doc.close();
            await waitFor(()=>doc.querySelector("#clicks_info") && clicks.size>=count,true);
        } finally {
            wakeClicks = undefined;
            proto.push = push;
        }
        if (clicks.size !== count) fail("Replay click count mismatch.");
        const index = (x,y) => {
            if (!Number.isInteger(x) || !Number.isInteger(y) || x<0 || x>=cols || y<0 || y>=rows) fail("Invalid replay coordinates.");
            return y*cols+x;
        };
        const events = [], field = Array(nodes.length).fill("0");
        let won = true, last = 0;
        for (const {x,y,time,type,touchCells:t} of clicks) {
            if (!Number.isSafeInteger(time) || time<last || !Array.isArray(t) || t.length%5 ||
                ![0,1,2,3].includes(type)) fail("Invalid replay click.");
            last = time;
            const opened = [];
            for (let i=0;i<t.length;i+=5) {
                const cell = index(t[i],t[i+1]), value = t[i+2], open = t[i+3], flag = t[i+4];
                if (!Number.isInteger(value) || value<0 || value===9 || value>12 ||
                    (open!==0 && open!==1) || (flag!==0 && flag!==1) || (open && flag)) fail("Invalid replay cell.");
                if (value===10 || value===11) field[cell]="1";
                if (value===11) won=false;
                if (open && value<=8) opened.push(cell);
            }
            const action = !t.length ? 4 : type===1 ? 2 : type===3 ? 3 : type===0 ? 1 : 0;
            if (!action) fail("Unknown replay action.");
            events.push([action,index(x,y),opened]);
        }
        await waitFor(()=>{
            if (!doc.querySelector("#top_area_face")?.className.includes(won?"face-win":"face-lose")) return false;
            const end = doc.querySelectorAll("#CellsBlock "+selector);
            if (end.length!==nodes.length) return false;
            mismatch = false;
            for (const n of end) {
                const cell = +n.dataset.y*cols + +n.dataset.x;
                const mine = /_flag\b|_type1[01]\b/.test(n.className);
                if (mine !== (field[cell]==="1")) mismatch = true;
            }
            return !mismatch;
        });
        if (location.href!==here || !board.isConnected) fail("Replay changed.");
        return [1,cols,rows,field.join(""),won,"WoM #"+id,events];
    } finally {
        observer?.disconnect();
        frame.remove();
    }
}
async function sendReplay(destination) {
    let tab;
    const pending = () => {
        try { return tab && !tab.closed && tab.location.href === "about:blank"; }
        catch { return false; }
    };
    try {
        if (destination) {
            tab = window.open("about:blank","_blank");
            if (!tab) throw new Error("Allow pop-ups to open MSS Reviewer in a new tab.");
            tab.opener = null;
        }
        const code = await encode(await capture());
        if (tab) {
            if (pending()) tab.location.replace(destination + "#review=" + code);
            return;
        }
        try {
            await navigator.clipboard.writeText(code);
        } catch {
            prompt("Copy this replay and paste in MSS Reviewer:", code);
            return;
        }
        alert(navigator.language.startsWith("zh")
            ? "录像码已复制，回到 MSS 复盘页面按 Ctrl+V 粘贴。"
            : "Replay copied. Paste it in MSS Reviewer (Ctrl+V).");
    } catch (error) {
        if (pending()) tab.close();
        alert("MSS: " + error.message);
    }
}

export function bookmark() {
    const link = byId("review-bookmark");
    const base = location.protocol === "file:" ? "" : location.href.split("#")[0];
    const script = "(async()=>{" + encode.toString() + ";" + capture.toString() + ";await (" + sendReplay.toString() + ")(" +
        JSON.stringify(base) + ")})()";
    link.href = "javascript:" + encodeURIComponent(script.replace(/\n\s*/g," "));
    link.onclick = event => event.preventDefault();
    byId("review-hint").dataset.i18n = base ? "reviewWeb" : "reviewLocal";
}

function legacy(record) {
    const [version,cols,rows,layout,,,events] = record;
    if (version !== 1) throw new Error("version");
    const flags = new Set(), actions = [];
    for (const [type,cell,opened] of events) {
        const kind = ["playUntilNoSafe","open",flags.has(cell) ? "unflag" : "flag","chord","idle"][type];
        if (!kind) throw new Error("action");
        actions.push({kind,cell});
        if (kind === "flag") flags.add(cell);
        if (kind === "unflag") flags.delete(cell);
        for (const id of opened) flags.delete(id);
    }
    return {rows,cols,mines:layout.split("1").length-1,source:{layout},actions,legacy:true};
}

export async function parseReplay(input) {
    const text = (typeof input === "string" ? input : await input.text()).trim();
    if (text.startsWith("{") || text.startsWith("[")) {
        const data = JSON.parse(text);
        return Array.isArray(data) ? legacy(data) : data;
    }
    const code = text.split("#review=").pop();
    if (code.startsWith("MSS1.")) return legacy(await decode(code.slice(5)));
    const fragment = code.includes("#p") ? code.slice(code.indexOf("#p")) : "#"+code;
    if (!fragment.startsWith("#p")) throw new Error("fragment");
    return {fragment};
}
