// 复盘使用落子前的可见盘面。导入文件只读取导出器的数据段。
const reviewer = (() => {
    const get = name => byId("review-" + name);
    const colors = { Great: "#5c8bb0", Best: "#81b64c", Good: "#96af8b", Inaccurate: "#f7c631",
        Mistake: "#e58f2a", Blunder: "#ca3431", reviewOpening: "#45596d", reviewUnknown: "#96a0ae", reviewPending: "#d1d8e1" };
    const title = grade => grade.startsWith("review") ? tr(grade) : grade;
    const label = step => step.move ? candidateMoveLabel(step.move, game) : step.noChange != null ? tr("reviewIdle") + " · " + cellCoordinate(step.noChange,game) : tr("reviewAuto");
    let game, current = 0, timer, controller;
    function evaluate(step) {
        const [first, second] = step.moves;
        if (!first) return;
        const chosen = step.moves.find(({ move }) => move.cell === step.move.cell && move.kind === step.move.kind &&
            (move.kind !== ThrPAction.Chord || ["addFlags","removeFlags"].every(key =>
                move[key].length === step.move[key].length && move[key].every(cell => step.move[key].includes(cell)))));
        if (!chosen) return;
        if (first.score === null) {
            step.grade = "Best";
            return;
        }
        step.loss = first.score - chosen.score;
        step.grade = step.loss >= 2 ? "Blunder" : step.loss >= 1 ? "Mistake" : step.loss >= .5 ? "Inaccurate" :
            step.loss > 0 ? "Good" : second && first.score - second.score >= 1 ? "Great" : "Best";
    }
    function playbackIcon(playing) {
        const button = get("play");
        button.textContent = playing ? "⏸" : "▶";
        button.title = tr(playing ? "reviewPause" : "reviewStart");
        button.setAttribute("aria-label", button.title);
    }
    function stop() {
        if (!timer) return;
        clearInterval(timer);
        timer = null;
        playbackIcon(false);
    }
    function paint() {
        const step = game.steps[current];
        const grade = step?.grade ?? "reviewOpening";
        const result = tr(game.won ? "victory" : "gameOver");
        get("position").textContent = tr("reviewPosition", Math.min(current + 1, game.steps.length), game.steps.length, game.steps[current+1]?.clicks ?? game.clicks, game.clicks);
        get("title").style.setProperty("--grade", colors[grade]);
        get("title").textContent = step ? title(grade) : result;
        get("action").textContent = step ? label(step) + (step.loss > 0 ? "   −" + step.loss.toFixed(2) : "") : "";
        get("message").textContent = step?.island ? tr("reviewIsland", ...step.island) : step?.error || (step?.proved ? tr("reviewProved") : game.cols !== 16 ? tr("thrpNNHint") : "");
        get("prev").disabled = current === 0;
        get("next").disabled = !step;
        if (!step) stop();
        const track = get("track");
        const previous = track.querySelector("[aria-current]");
        const segment = track.children[current];
        if (previous) {
            previous.removeAttribute("aria-current");
            previous.tabIndex = -1;
        }
        if (segment) {
            segment.setAttribute("aria-current", "true");
            segment.tabIndex = 0;
            if (track.scrollWidth > track.clientWidth) {
                const rect = segment.getBoundingClientRect(), bounds = track.getBoundingClientRect();
                if (rect.left < bounds.left + 5) track.scrollLeft += rect.left - bounds.left - 5;
                if (rect.right > bounds.right - 5) track.scrollLeft += rect.right - bounds.right + 5;
            }
        }
        if (track.contains(document.activeElement))
            (segment ?? get("prev")).focus({ preventScroll: true });
        resetCandidateSelection();
        candidateRows.scrollTop = 0;
        render();
    }
    function timeline(changedIndex) {
        const counts = {};
        game.steps.forEach((step, index) => {
            if (changedIndex === undefined || index === changedIndex) {
                const segment = get("track").children[index];
                segment.style.setProperty("--grade", colors[step.grade]);
                segment.title = (index + 1) + " · " + title(step.grade) + " · " + label(step);
            }
            counts[step.grade] = (counts[step.grade] ?? 0) + 1;
        });
        const worst = ["Blunder", "Mistake", "Inaccurate"].find(key => counts[key]);
        get("legend").replaceChildren();
        for (const key of Object.keys(colors)) {
            if (!counts[key] && key.startsWith("review")) continue;
            const item = textElement("span", title(key) + " " + (counts[key] ?? 0));
            item.style.setProperty("--grade", colors[key]);
            if (key === worst) {
                const hint = textElement("button", "?", "help-icon");
                hint.type = "button";
                hint.title = tr("reviewCaution");
                hint.setAttribute("aria-label", hint.title);
                item.append(hint);
            }
            get("legend").append(item);
        }
    }
    async function analyze(signal) {
        const frames = game.steps;
        for (let i = 0; i < frames.length; ++i) {
            const step = frames[i];
            if (step.grade !== "reviewPending" && !step.checkIslands) continue;
            try {
                const next = frames[i+1] ?? game;
                const reviewAfter = Array.from(next.cells, (v,j) => next.playerFlags.has(j) ? "F" : v === "*" ? "?" : v).join("");
                const fields = { ...thrpSnapshot(step), algo: shapeAlgo.value, ...thrpSettings("nn", true, "value") };
                const query = changes => requestApi("/api/analyze-thrp/stream", { ...fields, ...changes }, { signal, onProgress() {} });
                let result = await query({ reviewAfter });
                if (signal.aborted) return;
                if (step.checkIslands && result.islandBefore === undefined) {
                    delete step.checkIslands;
                    continue;
                }
                if (result.clearedCells) {
                    // 仅传给分析器。时间轴和盘面仍保留真实点击、旗帜及未揭格。
                    const cells = result.clearedCells;
                    result = await query({ cells, clicks: step.clicks + result.islandBefore,
                        playerFlags: Array.from(cells, (v,j) => v === "?" ? playerFlags[j] : "0").join("") });
                    if (signal.aborted) return;
                }
                delete step.checkIslands;
                delete step.loss;
                if (result.islandAfter !== undefined) {
                    const spent = next.clicks - step.clicks;
                    step.island = [result.islandBefore, spent, result.islandAfter];
                    step.grade = spent + result.islandAfter > result.islandBefore ? "Blunder" : "Best";
                    step.proved = false;
                    step.moves = [];
                } else {
                    step.proved = result.reason === ThrPReason.Proved;
                    step.moves = result.engine === ThrPEngine.NN ? result.moves.filter(m => m.score !== null).sort((a,b) => b.score - a.score)
                        : result.move && (step.proved || result.reason === ThrPReason.Searched) ? [{ move: result.move, score: null }] : [];
                    step.grade = "reviewUnknown";
                    evaluate(step);
                }
            } catch (error) {
                if (signal.aborted) return;
                step.grade = "reviewUnknown";
                step.error = error.message;
            }
            timeline(i);
            if (frames[current] === step) paint();
        }
    }
    function showWorkspace(reviewing) {
        get("replace").hidden = get("share").hidden = !reviewing || !game;
        get("error").hidden = true;
        get("empty").hidden = !reviewing || !!game;
        document.querySelector("main").hidden = reviewing && !game;
        for (const item of document.querySelectorAll(".solver-controls, #board-data, #open-settings, #play-until-no-safe, #new-game"))
            item.hidden = reviewing;
        document.querySelector(".review-controls").hidden = get("stats").hidden = get("summary").hidden = !reviewing;
    }
    function leave() {
        ++revision;
        document.body.classList.remove("review-drag");
        stop();
        controller?.abort();
        showWorkspace(false);
    }
    function open(data) {
        stop();
        controller?.abort();
        clearThrPResult();
        selectedCell = -1;
        boardPresses.clear();
        ++probabilityRevision;
        probabilities = null;
        probabilityPending = false;
        candidateCount = "";
        search.clear();
        mode = "reviewer";
        playbackIcon(false);
        get("mode").checked = true;
        if (data) {
            current = 0;
            game = data;
            for (const frame of [...game.steps, game]) {
                frame.rows = game.rows;
                frame.cols = game.cols;
                frame.mines = game.mines;
            }
        }
        showWorkspace(true);
        if (!game) return;
        setMessage(boardMessage, game.won ? "victory" : "lostMessage", game.won ? "success" : "error");
        const { solved, total } = game.bv;
        get("stats").replaceChildren();
        for (const [key, value] of [["3BV", game.won ? total : solved + " / " + total], ["DOM", game.dom],
            ["ThrP", (100 * solved / game.clicks).toFixed(2) + "%"], [tr("clickCount"), game.clicks],
            ["DOM / " + tr("clickCount"), game.won && game.dom ? (game.dom / game.clicks).toFixed(4) : null]]) {
            if (value == null) continue;
            const row = document.createElement("div");
            row.className = "candidate-row";
            row.append(key, textElement("strong", value));
            get("stats").append(row);
        }
        get("track").replaceChildren(...game.steps.map((step, i) => {
            const button = document.createElement("button");
            button.tabIndex = -1;
            button.onclick = () => go(i);
            return button;
        }));
        timeline();
        paint();
        controller = new AbortController();
        analyze(controller.signal);
    }
    function go(index) {
        stop();
        if (index < 0 || index > game.steps.length || index === current) return;
        current = index;
        paint();
    }
    function play() {
        if (timer) return stop();
        if (current === game.steps.length) go(0);
        playbackIcon(true);
        timer = setInterval(() => { ++current; paint(); }, 750);
    }
    get("prev").onclick = () => go(current - 1);
    get("next").onclick = () => go(current + 1);
    get("play").onclick = play;
    get("mode").onchange = () => open();
    get("open").onclick = () => open({ ...playState, bv: countThreeBV(playState), steps: playState.reviewSteps });
    function fromExport(data) {
        const cells = Array(256).fill("?");
        const flags = new Set();
        let clicks = 0;
        function action([kind, cell, addFlags = [], removeFlags = []]) {
            if (![1,2,3].includes(kind) || [cell,...addFlags,...removeFlags].some(x => !Number.isInteger(x) || x < 0 || x >= 256))
                throw new Error("Invalid move");
            return {kind, cell, addFlags, removeFlags};
        }
        if (!/^[01]{256}$/.test(data.layout) || !data.steps.length || data.steps.length > 2048 || typeof data.won !== "boolean" || typeof data.seed !== "string") throw new Error("Invalid replay");
        const steps = data.steps.map(([source, paid, raw, diff, selected, candidates]) => {
            if (!Number.isInteger(paid) || paid <= clicks || ![0,1,2,3].includes(source)) throw new Error("Invalid step");
            const move = action(raw);
            const step = { cells: cells.join(""), playerFlags: new Set(flags), clicks, move, proved: source === 1, checkIslands: source !== 0,
                grade: source === 0 ? "reviewOpening" : "Best", moves: [] };
            if (source === 3) {
                if (candidates.some(c => !Number.isFinite(c[1]))) throw new Error("Invalid score");
                step.moves = candidates.filter(c => c[2]).map(([m, score]) => ({move: action(m), score})).sort((a,b) => b.score - a.score);
                step.grade = "reviewUnknown";
                evaluate(step);
            }
            for (let i = 0; i < diff.length; i += 2) {
                const cell = diff[i], value = diff[i+1];
                if (!Number.isInteger(cell) || cell < 0 || cell >= 256 || !/^[0-8F?]$/.test(value)) throw new Error("Invalid cell");
                if (value === "F") flags.add(cell);
                else flags.delete(cell);
                cells[cell] = value === "F" ? "?" : value;
            }
            clicks = paid;
            return step;
        });
        if (!data.won) cells.forEach((v,i) => { if (data.layout[i] === "1") cells[i] = "*"; });
        return { rows:16, cols:16, mines:40, won:data.won, seed:data.seed, layout:data.layout, dom:data.dom,
            steps, clicks, cells:cells.join(""), playerFlags:flags, bv:{solved:data.solved,total:data.bv} };
    }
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
    // 链接只保存雷图、操作与揭格变化。接收端用当前引擎重新评价。
    function exportGame(source) {
        if (source.record) return source.record;
        const events = [];
        source.steps.forEach((step, i) => {
            const after = source.steps[i + 1] ?? source;
            const revealed = [];
            for (let j = 0; j < step.cells.length; j++)
                if (step.cells[j] === "?" && /[0-8]/.test(after.cells[j])) revealed.push(j);
            const move = step.move;
            if (!move) {
                events.push([0, null, revealed, after.clicks - step.clicks]);
                return;
            }
            for (const cell of [...move.addFlags, ...move.removeFlags]) events.push([2, cell, []]);
            events.push([move.kind, move.cell, revealed]);
        });
        return [1, source.cols, source.rows, source.minefield ?? source.layout, source.won, source.seed ?? "", events, source.dom];
    }
    function fromRecord(record) {
        const [version, cols, rows, minefield, won, seed, events, dom] = record;
        const size = cols * rows;
        const valid = cell => Number.isInteger(cell) && cell >= 0 && cell < size;
        const check = ok => { if (!ok) throw new Error("Invalid replay"); };
        check(version === 1 && Number.isInteger(rows) && Number.isInteger(cols) && typeof seed === "string" && seed.length <= 64);
        const mines = {"9x9":10,"16x16":40,"30x16":99}[cols+"x"+rows];
        check(mines && typeof minefield === "string" && minefield.length === size && /^[01]+$/.test(minefield) &&
            minefield.split("1").length - 1 === mines && typeof won === "boolean");
        check(Array.isArray(events) && events.length && events.length <= 2048 && (dom == null || Number.isInteger(dom) && dom > 0 && dom <= size));
        const state = { cols, rows, mines, minefield, seed, won, dom, clicks: 0, firstMove: true, playerFlags: new Set(),
            cells: "?".repeat(size), reviewSteps: [], record };
        state.numbers = numberCells(minefield, state);
        const cells = [...state.cells];
        for (const [kind, cell, opened, cost = 1] of events) {
            check([0,1,2,3,4].includes(kind) && (kind ? valid(cell) : cell === null) && Array.isArray(opened));
            check(Number.isInteger(cost) && cost >= 1 && cost <= 2 * size && (!kind || cost === 1));
            if (kind === 4) {
                check(!opened.length);
                state.reviewSteps.push({ cells: state.cells, playerFlags: new Set(state.playerFlags), clicks: state.clicks,
                    noChange: cell, grade: "reviewUnknown" });
            } else {
                check(kind !== 2 || cells[cell] === "?" && !opened.length);
                recordPlayMove(kind, cell, state);
            }
            if (kind === 2 && !state.playerFlags.delete(cell)) state.playerFlags.add(cell);
            for (const target of opened) {
                check(valid(target) && cells[target] === "?" && minefield[target] === "0");
                cells[target] = state.numbers[target];
                state.playerFlags.delete(target);
            }
            if (opened.length) state.firstMove = false;
            state.cells = cells.join("");
            state.clicks += cost;
        }
        check(won === (cells.filter(v => v === "?").length === mines));
        if (!won) state.cells = cells.map((v,i) => minefield[i] === "1" ? "*" : v).join("");
        state.bv = countThreeBV(state);
        state.steps = state.reviewSteps;
        return state;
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
    const base = new URL("efficiency/", document.baseURI).href;
    const local = location.protocol === "file:";
    const bookmark = get("bookmark");
    const script = "(async()=>{" + encode.toString() + ";" + capture.toString() + ";await (" + sendReplay.toString() + ")(" +
        JSON.stringify(local ? "" : base) + ")})()";
    bookmark.href = "javascript:" + encodeURIComponent(script.replace(/\n\s*/g," "));
    bookmark.onclick = event => event.preventDefault();
    get("hint").dataset.i18n = local ? "reviewLocal" : "reviewWeb";
    get("hint").textContent = tr(get("hint").dataset.i18n);
    get("share").textContent = tr(local ? "reviewCopy" : "reviewLink");
    get("share").onclick = async () => {
        const payload = await encode(exportGame(game));
        const text = local ? payload : base + "#review=" + payload;
        try {
            await navigator.clipboard.writeText(text);
            get("share").textContent = tr("reviewCopied");
            setTimeout(() => get("share").textContent = tr(local ? "reviewCopy" : "reviewLink"), 1700);
        } catch {
            prompt(tr(local ? "reviewCopy" : "reviewLink"), text);
        }
    };
    let revision = 0;
    async function receive(input) {
        const request = ++revision;
        get("error").hidden = true;
        try {
            if (input instanceof File && input.size > 16000000) throw new Error("File too large");
            const text = (typeof input === "string" ? input : await input.text()).trim();
            const code = text.match(/^(?:(?:https?:\/\/[^#\s]+)?#review=)?MSS1\.([a-zA-Z0-9_-]+)$/);
            const html = text.match(/<script type="application\/octet-stream" id="replay">([A-Za-z0-9+/=\s]+)<\/script>/);
            if (!code && !html) throw new Error("Invalid input");
            const decoded = await decode((code ?? html)[1]);
            if (request !== revision || mode !== "reviewer") return;
            const data = code ? fromRecord(decoded) : fromExport(decoded);
            open(data);
        } catch (error) {
            if (request !== revision || mode !== "reviewer") return;
            setMessage(get("error"), "reviewInvalid", "error");
        }
    }
    get("browse").onclick = () => get("file").click();
    get("file").onchange = event => {
        const file = event.target.files[0];
        if (file) receive(file);
        event.target.value = "";
    };
    get("replace").onclick = () => {
        if (location.hash.startsWith("#review=")) history.replaceState(null,"",base);
        ++revision;
        game = null;
        open();
    };
    function acceptTransfer(transfer) {
        const input = transfer.files[0] ?? transfer.getData("text/plain");
        if (input) receive(input);
    }
    document.addEventListener("paste", event => {
        if (mode !== "reviewer" || !event.clipboardData) return;
        event.preventDefault();
        acceptTransfer(event.clipboardData);
    });
    document.addEventListener("dragover", event => {
        if (mode !== "reviewer") return;
        event.preventDefault();
        document.body.classList.add("review-drag");
    });
    document.addEventListener("dragleave", event => {
        if (!event.relatedTarget) document.body.classList.remove("review-drag");
    });
    document.addEventListener("drop", event => {
        if (mode !== "reviewer") return;
        event.preventDefault();
        document.body.classList.remove("review-drag");
        acceptTransfer(event.dataTransfer);
    });
    function fromLocation() {
        if (!location.hash.startsWith("#review=")) return;
        if (!isEfficiency()) selectEnvironment("efficiency");
        open();
        receive(location.hash);
    }
    window.addEventListener("hashchange", fromLocation);
    return {
        get frame() { return game?.steps[current] ?? game; },
        get seed() { return game.seed; },
        leave, fromLocation,
        key(event) {
            if (!game || event.altKey || event.metaKey || event.ctrlKey) return;
            if (event.key === "ArrowLeft") go(current - 1);
            else if (event.key === "ArrowRight") go(current + 1);
            else if (event.code === "Space" && !event.target.closest("button")) play();
            else return;
            event.preventDefault();
        }
    };
})();
