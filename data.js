import {byId} from "./view.js";
import {tr} from "./i18n.js";
import {request} from "./api.js";

const modes = {play:"Play",editor:"Editor",analysis:"Analysis",review:"Reviewer"};

function draft(source) {
    const {rows,cols,mines} = source;
    const board = {rows,cols,mines,flags:source.flags ?? [],usedFlags:source.usedFlags ?? [],opens:source.opens ?? 0};

    const cells = [...source.cells];
    for (const cell of source.candidates ?? []) cells[cell] = "G";
    cells.forEach((v,i)=>{
        if (v === "F") {
            cells[i] = "?";
            board.flags.push(i);
        }
    });
    return {...board,cells:cells.join("")};
}

function david({rows,cols,mines,cells,flags}) {
    const lines = [cols+"x"+rows+"x"+mines];
    const values = [...cells.replace(/[?MSG]/g,"H")];
    for (const i of flags) values[i] = "F";
    for (let i=0;i<rows;i++) lines.push(values.slice(i*cols,(i+1)*cols).join(""));
    return lines.join("\n");
}

function fragment(text) {
    return text.match(/^(?:https?:\/\/[^#\s]+)?(#(?:[pae][\w-]+|review=[\w.-]+))$/)?.[1];
}

function parse(text, review) {
    const hash = fragment(text);
    if (review || hash?.startsWith("#review=") || text.startsWith("MSS1.") || text.startsWith("["))
        return {mode:"review",source:hash ?? text};
    if (hash) return {hash};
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
    let board, version = 0;
    function update() {
        review.hidden = !fragment(input.value.trim())?.startsWith("#p");
        submit.disabled = !input.value.trim();
        status.textContent = "";
        manual.hidden = true;
    }
    byId("board-data").onclick = async () => {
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
    input.ondragover = event => event.preventDefault();
    input.ondrop = async event => {
        event.preventDefault();
        const transfer = event.dataTransfer;
        try {
            input.value = transfer.files.length ? await transfer.files[0].text() : transfer.getData("text/plain");
            update();
        } catch { status.textContent = tr("badImport"); }
    };
    async function accept(asReview) {
        submit.disabled = review.disabled = true;
        try {
            const data = parse(input.value.trim(),asReview);
            await load(data);
            const hash = data.hash ?? (data.mode === "review" ? fragment(data.source)?.replace(/^#p/,"#review=p") : "");
            history.replaceState(null,"",location.pathname+location.search+(hash || ""));
            dialog.close();
        } catch { status.textContent = tr("badImport"); }
        finally { submit.disabled = review.disabled = false; }
    }
    submit.onclick = () => accept(false);
    review.onclick = () => accept(true);
}
