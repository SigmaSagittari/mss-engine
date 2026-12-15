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
async function capture(destination) {
    const fail = reason => { throw new Error(reason); };
    const id = location.pathname.match(/\/game\/(\d+)\/?$/)?.[1];
    const q = selector => document.querySelector(selector);
    const board = q("#CellsBlock"), track = q("#replay_timeline"), cursor = q("#replay_cursor");
    if (location.hostname !== "minesweeper.online" || !id || !track?.offsetWidth || !board || !cursor ||
        !q("#replay_play_btn")?.offsetWidth || q("#CellsBlock_g2")?.offsetWidth) fail("Open a finished WoM replay and pause playback.");
    const nodes = [...board.querySelectorAll(".cell[data-x][data-y]")];
    const cols = 1 + Math.max(...nodes.map(n=>+n.dataset.x)), rows = 1 + Math.max(...nodes.map(n=>+n.dataset.y));
    if (nodes.length !== cols*rows || !["9x9","16x16","30x16"].includes(cols+"x"+rows)) fail("Standard replays only.");
    nodes.sort((a,b)=>a.dataset.y-b.dataset.y || a.dataset.x-b.dataset.x);
    if (!window.$?.fn?.jquery) fail("Replay controls unavailable.");
    const count = q("#clicks_info")?.textContent.match(/\d+/g)?.reduce((a,b)=>a+Number(b),0);
    if (count < 2 || !count || count > 2048) fail("Replay click count unavailable.");
    const here = location.href;
    const read = () => nodes.map(n => /_flag\b/.test(n.className) ? "F" : n.className.match(/_type(\d+)/)?.[1] ?? "?");
    const origin = window.$(board).position();
    const timeline = track.getBoundingClientRect();
    const seek = x => track.dispatchEvent(new MouseEvent("mousedown",{clientX:timeline.left+x,bubbles:true}));
    const restore = parseFloat(cursor.style.left)+1;
    const events = [];
    const wait = ms=>new Promise(r=>setTimeout(r,ms));
    const next = () => {
        if (here !== location.href || !track.isConnected || !q("#replay_play_btn")?.offsetWidth) fail("Replay changed.");
        document.dispatchEvent(new KeyboardEvent("keydown",{bubbles:true,keyCode:39,which:39}));
    };
    let field,won;
    try {
        seek(0);
        const mines = Number([100,10,1].map(i=>q("#top_area_mines_"+i).className.match(/num(\d)/)?.[1]).join(""));
        let prev=read(), pos;
        for(let i=0;i<count;i++){
            const previous=cursor.style.left;
            next();
            if(previous===cursor.style.left) fail("Cannot separate all clicks in this replay.");
            const circle=q("#click_circle");
            if(i){
                if(!circle) fail("Enable the WoM replay cursor.");
                const size=parseFloat(circle.style.width);
                const index = (x,y)=>Math.round((y-origin.top)/size)*cols+Math.round((x-origin.left)/size);
                const prior=index(parseFloat(circle.style.left),parseFloat(circle.style.top));
                if(i===1) events[0][1]=prior;
                else if(pos!==prior) fail("Replay cursor out of sync.");
                await wait(115);
                pos=index(parseFloat(circle.style.left),parseFloat(circle.style.top));
            }
            const cells=read();
            const revealed=[];
            for(let j=0;j<cells.length;j++) if(cells[j]!==prev[j] && /^[0-8]$/.test(cells[j])) revealed.push(j);
            const flag= i && prev[pos]!==cells[pos] && (prev[pos]==="F" || cells[pos]==="F") && !revealed.length;
            events.push([flag?2:i && !revealed.length && !cells.some(v=>v==="11")?4:i && /^[0-8]$/.test(prev[pos])?3:1,pos,revealed]);
            prev=cells;
        }
        if (parseFloat(cursor.style.left)<track.offsetWidth-2) fail("Replay incomplete.");
        won=prev.filter(v=>/^[0-8]$/.test(v)).length===nodes.length-mines;
        field=prev.map(v=>won ? /^[0-8]$/.test(v)?"0":"1" : ["10","11","F"].includes(v)?"1":"0").join("");
        if(!field || field.split("1").length-1!==mines) fail("Mine layout unavailable.");
    } finally {
        if(here===location.href && track.isConnected) seek(restore);
    }
    return [1,cols,rows,field,won,"WoM #"+id,events];
}
async function sendReplay(destination) {
    try {
        const code = await encode(await capture());
        if (destination) location.assign(destination + "#review=" + code);
        else {
            try {
                await navigator.clipboard.writeText(code);
                alert("Replay copied. Paste it in MSS Reviewer (Ctrl+V).");
            } catch {
                prompt("Copy this replay and paste in MSS Reviewer:", code);
            }
        }
    } catch (error) {
        alert("MSS: " + error.message);
    }
}

export function bookmark() {
    const link = byId("review-bookmark");
    const base = location.href.split("#")[0];
    const script = "(async()=>{" + encode.toString() + ";" + capture.toString() + ";await (" + sendReplay.toString() + ")(" +
        JSON.stringify(base) + ")})()";
    link.href = "javascript:" + encodeURIComponent(script.replace(/\n\s*/g," "));
    link.onclick = event => event.preventDefault();
    byId("review-hint").dataset.i18n = "reviewWeb";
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
