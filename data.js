import {byId} from "./view.js?t=1797996023";
import {tr} from "./i18n.js?t=1797996023";
import {request} from "./api.js?t=1797996023";

const modes = {play:"Play",editor:"Editor",analysis:"Analysis",review:"Reviewer"};

function draft(source) {
    const {rows,cols,mines} = source;
    const flags = [...(source.flags ?? [])];
    const cells = [...source.cells];
    const candidates = new Set(source.candidates);
    cells.forEach((v,i)=>{
        if (v === "G") {
            cells[i] = "?";
            candidates.add(i);
        } else if (v === "F") {
            cells[i] = "?";
            if (!flags.includes(i)) flags.push(i);
        }
    });
    return {rows,cols,mines,flags,candidates:[...candidates],opens:source.opens ?? 0,cells:cells.join("")};
}

function david({rows,cols,mines,cells,flags}) {
    const lines = [cols+"x"+rows+"x"+mines];
    const values = [...cells.replace(/[?MS]/g,"H")];
    for (const i of flags) values[i] = "F";
    for (let i=0;i<rows;i++) lines.push(values.slice(i*cols,(i+1)*cols).join(""));
    return lines.join("\n");
}

function fragment(text) {
    return text.match(/^(?:https?:\/\/[^#\s]+)?(#(?:[pae][\w-]+|review=[\w.-]+))$/)?.[1];
}

async function openms(text, signal) {
    let url;
    try { url = new URL(text); }
    catch { return; }
    if (url.hostname !== "openms.top" || !["https:","http:"].includes(url.protocol)) return;
    if (url.port || url.username || url.password) throw new Error("badImport");
    const path = url.hash.startsWith("#/") ? url.hash.slice(1).split("?")[0] : url.pathname;
    const id = path.match(/^\/video\/([1-9]\d*)\/?$/)?.[1];
    if (!id) throw new Error("badImport");
    let response;
    try {
        response = await fetch("https://openms.top/api/video/"+id+"/board", {
            mode:"cors", credentials:"omit", redirect:"error",
            signal:AbortSignal.any([signal,AbortSignal.timeout(20000)])
        });
    } catch { throw new Error("openmsRequestFailed"); }
    if (response.status === 403 || response.status === 404) throw new Error("openmsUnavailable");
    if (!response.ok) throw new Error("openmsRequestFailed");
    const {level,board} = await response.json();
    if (board === null) throw new Error("openmsNoBoard");
    if (typeof level !== "string" || typeof board !== "string") throw new Error("badImport");
    const standard = {b:[8,8,10],i:[16,16,40],e:[16,30,99]}[level];
    const custom = level.match(/^c(\d+)_(\d+)_(\d+)$/);
    const [rows,cols,mines] = Array.isArray(standard) ? standard : custom ? custom.slice(1).map(Number) : [];
    if (![rows,cols,mines].every(Number.isSafeInteger) || rows < 1 || rows > 100 ||
        cols < 1 || cols > 100 || mines < 0 || mines > rows*cols) throw new Error("badImport");
    const bytes = atob(board), cells = rows*cols;
    if (btoa(bytes) !== board || bytes.length !== Math.ceil(cells/8) ||
        cells%8 !== 0 && bytes.charCodeAt(bytes.length-1) >> cells%8) throw new Error("badImport");
    // 接口按行优先、每字节低位在前编码，编辑器使用同顺序的 0/1 字符串。
    const layout = Array.from({length:cells}, (_,i) => (bytes.charCodeAt(i >> 3) >> (i & 7)) & 1).join("");
    if (layout.split("1").length-1 !== mines) throw new Error("badImport");
    return {rows,cols,mines,layout};
}

async function parse(text, review, signal) {
    const hash = fragment(text);
    if (review || hash?.startsWith("#review=") || text.startsWith("MSS1.") || text.startsWith("["))
        return {mode:"review",source:hash ?? text};
    if (hash) return {hash};
    const board = await openms(text,signal);
    if (board) return {mode:"editor",source:board};
    if (text.startsWith("{")) {
        const data = JSON.parse(text);
        if ("actions" in data) return {mode:"review",source:text};
        if ("cells" in data) return {mode:"analysis",source:draft(data)};
        if ("layout" in data) {
            const {rows,cols,mines,layout} = data;
            return {mode:"editor",source:{rows,cols,mines,layout}};
        }
    }
    const [head,...lines] = text.split(/\r?\n/);
    if (!/^\d+x\d+x\d+$/i.test(head)) throw new Error();
    const [cols,rows,mines] = head.split(/x/i).map(Number);
    if (lines.length !== rows || lines.some(line=>line.length!==cols)) throw new Error();
    return {mode:"analysis",source:draft({cols,rows,mines,cells:lines.join("").replaceAll("H","?")})};
}

export function initData(host, load) {
    const dialog = byId("data-dialog"), status = byId("board-export-status");
    const link = byId("share-url"), manual = byId("manual-copy"), input = byId("import-input");
    const submit = byId("import-board-string"), review = byId("import-review");
    const copyLink = byId("copy-link");
    let board, version = 0, importing;
    function update() {
        review.hidden = !fragment(input.value.trim())?.startsWith("#p");
        submit.disabled = !!importing || !input.value.trim();
        input.readOnly = review.disabled = !!importing;
        status.textContent = "";
        manual.hidden = true;
    }
    byId("board-data").onclick = async () => {
        importing?.abort();
        importing = undefined;
        const id = ++version;
        const state = host.current(), mode = host.mode;
        byId("share-section").hidden = !state;
        byId("text-exports").hidden = mode === "review";
        input.value = link.value = "";
        copyLink.disabled = true;
        update();
        dialog.showModal();
        if (!state) return;
        board = mode === "editor" ? {rows:state.rows,cols:state.cols,mines:state.mines,layout:state.layout} : state.board;
        try {
            const {fragment} = await request("url/encode",{mode:modes[mode]});
            if (id !== version) return;
            const hash = mode === "review" ? "#review="+fragment.slice(1) : fragment;
            link.value = location.href.split("#")[0]+hash;
            copyLink.disabled = false;
        } catch { status.textContent = tr("requestFailed"); }
    };
    async function copy(text, field = manual) {
        manual.hidden = true;
        try {
            await navigator.clipboard.writeText(text);
            status.textContent = tr(field === link ? "copiedLink" : "copyDone");
        } catch {
            field.value = text;
            field.hidden = false;
            field.focus();
            field.select();
            status.textContent = tr("manualCopy");
        }
    }
    copyLink.onclick = () => {
        history.replaceState(null,"",link.value);
        copy(link.value,link);
    };
    byId("export-json").onclick = () => copy(JSON.stringify(board));
    byId("export-davidnhill").onclick = () => {
        if (!board.layout) return copy(david(board));
        const cells = host.current().cells.map(v=>v==="*"?"F":v).join("");
        copy(david({...board,cells,flags:[]}));
    };
    input.oninput = update;
    dialog.addEventListener("close", () => { if (!dialog.open) importing?.abort(); });
    input.ondragover = event => event.preventDefault();
    input.ondrop = async event => {
        event.preventDefault();
        if (importing) return;
        const transfer = event.dataTransfer;
        try {
            input.value = transfer.files.length ? await transfer.files[0].text() : transfer.getData("text/plain");
            update();
        } catch { status.textContent = tr("badImport"); }
    };
    async function accept(asReview) {
        if (importing) return;
        const pending = importing = new AbortController(), id = version;
        input.readOnly = submit.disabled = review.disabled = true;
        try {
            const data = await parse(input.value.trim(),asReview,pending.signal);
            if (pending.signal.aborted || id !== version) return;
            await load(data);
            if (pending.signal.aborted || id !== version) return;
            const hash = data.hash ?? (data.mode === "review" ? fragment(data.source)?.replace(/^#p/,"#review=p") : "");
            history.replaceState(null,"",location.pathname+location.search+(hash || ""));
            dialog.close();
        } catch (error) {
            if (!pending.signal.aborted && id === version)
                status.textContent = tr(["openmsUnavailable","openmsNoBoard","openmsRequestFailed"].includes(error?.message) ? error.message : "badImport");
        } finally {
            if (importing === pending) {
                importing = undefined;
                submit.disabled = !input.value.trim();
                input.readOnly = review.disabled = false;
            }
        }
    }
    submit.onclick = () => accept(false);
    review.onclick = () => accept(true);
}
