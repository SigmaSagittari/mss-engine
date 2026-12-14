const longPressFlag = byId("long-press-flag");
const longPressDuration = byId("long-press-duration");
longPressDuration.addEventListener("change", () => {
    if (longPressDuration.validity.valid)
        longPressDuration.defaultValue = longPressDuration.value;
    else
        longPressDuration.value = longPressDuration.defaultValue;
});

const newDialog = byId("new-dialog");
const dataDialog = byId("data-dialog");
const thrpDialog = byId("thrp-dialog");
const rowsInput = byId("rows");
const colsInput = byId("cols");
const minesInput = byId("mines");
const newForm = byId("new-form");
const effInput = byId("eff-znt");
const effDom = byId("eff-dom");
const effWarning = byId("eff-znt-warning");
const effInfo = byId("eff-znt-info");
const effProgress = byId("eff-progress");
const reuseSeed = byId("reuse-seed");
const effDefaults = { beginner: 200, intermediate: 180, advanced: 160 };
let playDifficulty = difficulty.value;
let effDifficulty = playDifficulty;
effDom.checked = effDifficulty === "beginner";
let effActive = false;
let effGeneration = null;

const backgroundInput = byId("eff-background");
const splitInput = byId("eff-split");
const capacityInput = byId("eff-capacity");
const limitInput = byId("eff-limit");
let inventory = null;
let waitingPool = null;
let savedDom = null;

function usesSplit() {
    return isEfficiency() && difficulty.value === "intermediate" && splitInput.checked;
}

function poolOptions() {
    const level = difficulty.value, znt = Number(efficiencyThreshold()), split = usesSplit();
    if (!(znt > 0) || (!split && !backgroundInput.checked)) return null;
    const [rows, cols, mines] = presets[level] || [rowsInput.valueAsNumber, colsInput.valueAsNumber, minesInput.valueAsNumber];
    return { difficulty: level, rows, cols, mines, znt, dom: split || effDom.checked, split };
}

// 原生采样线程和网页专用 Worker 自行推进。前端只取库存快照或一张开局图。
let splitQueue = Promise.resolve();
class EffPool {
    constructor(options, seed) {
        this.options = options;
        this.key = JSON.stringify(options);
        this.seed = seed || makeRandomSeed();
        this.manual = !!seed;
        this.items = [];
        this.roots = this.calls = this.stock = 0;
        this.rate = null;
        this.board = null;
        this.seen = 0;
    }

    get ready() {
        return !!this.board || this.items.length > 0;
    }

    take() {
        if (this.options.split) {
            const board = this.board;
            this.board = null;
            return board;
        }
        const index = Math.floor(Math.random() * this.items.length);
        const board = this.items[index];
        this.items[index] = this.items.at(-1);
        this.items.pop();
        this.stock = this.items.length;
        this.rate = this.stock < 2 ? null : 0;
        return board;
    }

    splitRequest(action) {
        const fields = { ...this.options, seed: formatRngSeed(this.seed), manual: this.manual, action,
            capacity: capacityInput.valueAsNumber, limit: limitInput.valueAsNumber };
        // 先停旧任务再启动新任务，避免异步请求到达顺序颠倒。
        const send = () => requestApi("/api/eff-board", fields);
        splitQueue = splitQueue.then(send, send);
        return splitQueue;
    }

    async step(signal) {
        if (this.options.split) {
            const result = await this.splitRequest(waitingPool === this ? "take" : "fill");
            signal.throwIfAborted();
            this.calls = result.domCalls;
            this.roots = result.roots;
            this.stock = result.stock;
            this.rate = this.stock < 2 ? null : result.rate;
            if (result.minefield) this.board = result;
            return;
        }
        const result = await requestApi("/api/eff-board", { ...this.options, seed: formatRngSeed(this.seed) }, { signal });
        signal.throwIfAborted();
        this.calls += result.domCalls;
        this.roots += result.attempts;
        this.seed = parseRngSeed(result.nextSeed);
        if (!result.minefield) return;
        const n = ++this.seen;
        const k = capacityInput.valueAsNumber;
        const index = this.items.length < k ? this.items.length : Math.floor(Math.random() * n);
        if (index < k) this.items[index] = result;
        this.stock = this.items.length;
        this.rate = this.stock < 2 ? null : 0;
    }
}

function renderInventory() {
    const options = poolOptions();
    const panel = byId("eff-inventory");
    panel.hidden = !options || !!rngSeedInput.value && !waitingPool;
    if (panel.hidden) return;
    const pool = waitingPool || (inventory?.key === JSON.stringify(options) ? inventory : null);
    const n = pool?.stock || 0;
    const capacity = capacityInput.valueAsNumber;
    byId("eff-stock").textContent = tr("poolStock") + "  " + numberText(n) + " / " + numberText(capacity);
    byId("eff-related").textContent = tr("poolRate") + "  " + (pool?.rate == null ? "—" : numberText(pool.rate, { maximumFractionDigits: 3 }) + "%");
    byId("eff-fill").max = capacity;
    byId("eff-fill").value = n;
    byId("eff-method").textContent = tr(options.split ? "poolMethod" : "poolNatural");
    byId("eff-roots").textContent = tr("poolRoots") + "  " + numberText(pool?.roots || 0);
}

function refreshPool() {
    const pool = waitingPool || inventory;
    const active = pool && isEfficiency() && (waitingPool || backgroundInput.checked && pool.started);
    if (inventory && (!active || inventory !== pool)) inventory.controller?.abort();
    if (!active || pool.controller && !pool.controller.signal.aborted) return;
    const controller = new AbortController();
    pool.controller = controller;
    pumpPool(pool, controller);
}

async function pumpPool(pool, controller) {
    const { signal } = controller;
    const stop = () => {
        if (pool.options.split) pool.splitRequest("stop").catch(console.error);
    };
    signal.addEventListener("abort", stop, { once: true });
    try {
        while (!signal.aborted) {
            if (waitingPool === pool && !newDialog.open) return;
            if (waitingPool === pool && pool.ready) {
                const board = pool.take();
                const { difficulty, rows, cols, mines } = pool.options;
                if (pool.manual && inventory?.key !== pool.key) inventory = new EffPool(pool.options);
                inventory.started = true;
                playDifficulty = difficulty;
                waitingPool = null;
                setGeneration(null);
                startNewGame(rows, cols, mines, makeRandomSeed(), board);
                newDialog.close();
                if (pool.manual || !backgroundInput.checked) return;
            }
            await pool.step(signal);
            if (newDialog.open) renderInventory();
            // 仅控制界面查询频率，分裂计算独立于此计时器。
            if (pool.options.split && !pool.ready)
                await new Promise(resolve => setTimeout(resolve, waitingPool ? 16 : 100));
        }
    } catch (error) {
        if (!signal.aborted) {
            const message = localizedError(error);
            setLocalizedText(effProgress, message.key, ...message.args);
            if (waitingPool === pool) {
                waitingPool = null;
                setGeneration(null);
            }
        }
    } finally {
        signal.removeEventListener("abort", stop);
        if (!signal.aborted) stop();
        if (pool.controller === controller) {
            pool.controller = null;
            if (pool.manual) refreshPool();
        }
    }
}

async function requestPool(options, seed) {
    const controller = new AbortController();
    setGeneration(controller);
    try {
        await search.pause();
    } catch (error) {
        if (controller.signal.aborted) return;
        const message = localizedError(error);
        setLocalizedText(effProgress, message.key, ...message.args);
        setGeneration(null);
        return;
    }
    if (controller.signal.aborted || !newDialog.open) return;
    if (!seed && inventory?.key !== JSON.stringify(options)) {
        inventory?.controller?.abort();
        inventory = new EffPool(options);
    }
    waitingPool = seed ? new EffPool(options, seed) : inventory;
    if (waitingPool.ready || waitingPool.options.split) waitingPool.controller?.abort();
    renderInventory();
    refreshPool();
}

for (const input of [backgroundInput, splitInput, capacityInput, limitInput]) {
    const key = storagePrefix + input.id;
    const property = input.type === "checkbox" ? "checked" : "value";
    const saved = localStorage.getItem(key);
    if (saved !== null) input[property] = property === "checked" ? saved === "true" : saved;
    input.addEventListener("change", () => {
        if (!input.checkValidity()) input.value = localStorage.getItem(key) ?? input.defaultValue;
        localStorage.setItem(key, input[property]);
        if (input === splitInput && inventory?.options.difficulty === "intermediate") {
            inventory.controller?.abort();
            const started = inventory.started;
            const split = splitInput.checked;
            inventory = new EffPool({ ...inventory.options, split, dom: split || (savedDom ?? effDom.checked) });
            inventory.started = started;
        }
        if (inventory && !inventory.options.split) {
            while (inventory.items.length > capacityInput.valueAsNumber) inventory.take();
        }
        updateGameForm();
        refreshPool();
    });
}
environment.addEventListener("change", refreshPool);
window.addEventListener("pagehide", () => {
    waitingPool?.controller?.abort();
    inventory?.controller?.abort();
});
rngSeedInput.addEventListener("input", renderInventory);
effDom.addEventListener("change", renderInventory);

function updateGameForm() {
    const busy = !!effGeneration;
    customSettings.hidden = difficulty.value !== "custom";
    customSettings.disabled = customSettings.hidden || busy;
    minesInput.max = Math.max(0, rowsInput.valueAsNumber * colsInput.valueAsNumber - 1);
    for (const control of [difficulty, effInput, rngSeedInput, newForm.querySelector('[type="submit"]')])
        control.disabled = busy;
    reuseSeed.disabled = busy || !playState.seed;
    const split = usesSplit();
    if (split && savedDom === null) {
        savedDom = effDom.checked;
        effDom.checked = true;
    } else if (!split && savedDom !== null) {
        effDom.checked = savedDom;
        savedDom = null;
    }
    effDom.disabled = busy || !customSettings.hidden || split;
}

function efficiencyThreshold() {
    return isEfficiency() ? effInput.value : "";
}

function updateEffInputFeedback() {
    effInput.setCustomValidity(effInput.value && !(effInput.valueAsNumber > 0) ? tr("invalidEffInput") : "");
    effInfo.hidden = effDifficulty === "custom";
    effWarning.hidden = !(effInput.valueAsNumber > effDefaults[effDifficulty]);
    renderInventory();
}

function updateEffForm() {
    if (effDifficulty !== difficulty.value) {
        effDifficulty = difficulty.value;
        savedDom = null;
        effDom.checked = effDifficulty === "beginner";
        updateGameForm();
        effActive = false;
        effInput.value = "";
    }
    effInput.placeholder = effActive ? tr("noEffLimit") : effDefaults[effDifficulty] ?? tr("noEffLimit");
    effInput.classList.toggle("eff-inactive", !effActive);
    updateEffInputFeedback();
}

function showNewGame() {
    const { rows, cols, mines } = playState;
    difficulty.value = playDifficulty;
    rowsInput.value = rows;
    colsInput.value = cols;
    minesInput.value = mines;
    rngSeedInput.value = "";
    setLocalizedText(effProgress);
    updateGameForm();
    updateEffForm();
    newDialog.showModal();
    difficulty.focus();
}

function setGeneration(controller) {
    effGeneration?.abort();
    effGeneration = controller;
    updateGameForm();
}

async function generateNewGame(size, level, seed, threshold, dom) {
    const controller = new AbortController();
    setGeneration(controller);
    let nextSeed = formatRngSeed(seed ?? rng);
    let attempts = 0, domCalls = 0;
    let refreshAt = performance.now() + 150;
    const showProgress = () => setLocalizedText(effProgress, "effProgress", attempts, domCalls);
    showProgress();
    const [rows, cols, mines] = size;
    try {
        await search.pause();
        while (newDialog.open && !controller.signal.aborted) {
            const result = await requestApi("/api/eff-board", { rows, cols, mines, znt: threshold, seed: nextSeed, difficulty: level, dom }, { signal: controller.signal });
            if (!newDialog.open || controller.signal.aborted) return;
            attempts += result.attempts;
            domCalls += result.domCalls;
            if (result.minefield) {
                showProgress();
                inventory = new EffPool({ difficulty: level, rows, cols, mines, znt: Number(threshold), dom, split: false });
                inventory.started = true;
                playDifficulty = level;
                startNewGame(...size, parseRngSeed(result.nextSeed), result);
                newDialog.close();
                return;
            }
            nextSeed = result.nextSeed;
            if (performance.now() >= refreshAt) {
                showProgress();
                refreshAt = performance.now() + 150;
            }
        }
    } catch (error) {
        if (newDialog.open && !controller.signal.aborted) {
            const message = localizedError(error);
            setLocalizedText(effProgress, message.key, ...message.args);
        }
    } finally {
        if (effGeneration === controller) setGeneration(null);
    }
}

byId("new-game").addEventListener("click", showNewGame);
newDialog.addEventListener("close", () => {
    if (newDialog.open || !effGeneration) return;
    waitingPool?.controller?.abort();
    waitingPool = null;
    setGeneration(null);
    refreshPool();
});
difficulty.addEventListener("change", () => {
    updateGameForm();
    updateEffForm();
    setLocalizedText(effProgress);
});
effInput.addEventListener("focus", () => {
    if (effActive) return;
    effActive = true;
    effInput.value = effDefaults[effDifficulty] ?? "";
    updateEffForm();
});
effInput.addEventListener("input", updateEffInputFeedback);
byId("open-znt").addEventListener("click", () => {
    showZntDistribution(effDifficulty, effWarning.hidden ? undefined : effInput.valueAsNumber);
});
customSettings.addEventListener("input", updateGameForm);
reuseSeed.addEventListener("click", () => {
    rngSeedInput.value = playState.seed;
    rngSeedInput.select();
    renderInventory();
});
newForm.addEventListener("submit", event => {
    event.preventDefault();
    if (effGeneration) return;
    const level = difficulty.value;
    const size = presets[level] || [rowsInput.valueAsNumber, colsInput.valueAsNumber, minesInput.valueAsNumber];
    const seed = parseRngSeed(rngSeedInput.value);
    const threshold = efficiencyThreshold();
    const options = poolOptions();
    if (options) return requestPool(options, seed);
    inventory?.controller?.abort();
    inventory = null;
    if (threshold) return generateNewGame(size, level, seed, threshold, effDom.checked);
    newDialog.close();
    playDifficulty = level;
    startNewGame(...size, seed);
});
for (const button of document.querySelectorAll("[data-close]"))
    button.addEventListener("click", () => button.closest("dialog").close());

function formatDavidBoardString({ rows, cols, mines, cells }) {
    const lines = [`${cols}x${rows}x${mines}`];
    for (let row = 0; row < rows; ++row)
        lines.push(cells.slice(row * cols, (row + 1) * cols).replace(/[?MS]/g, "H"));
    return lines.join("\n");
}

function parseDavidBoardString(text) {
    const [header, ...lines] = text.split(/\r?\n/);
    const dimensions = header.match(/^(\d+)x(\d+)x(\d+)$/i);
    if (!dimensions)
        throw new UiError("unknownBoardFormat");
    const cols = Number(dimensions[1]);
    const rows = Number(dimensions[2]);
    const mines = Number(dimensions[3]);
    if (lines.length !== rows || lines.some(line => line.length !== cols))
        throw new UiError("invalidDavidSize");
    return { rows, cols, mines, cells: lines.join("").replace(/H/g, "?") };
}

function parseBoardString(text) {
    const source = text.trim();
    let board;
    if (source.startsWith("{")) {
        try {
            board = JSON.parse(source);
        } catch (error) {
            if (!(error instanceof SyntaxError)) throw error;
            throw new UiError("unknownBoardFormat");
        }
    } else {
        board = parseDavidBoardString(source);
    }
    const { rows, cols, mines, cells: encodedCells } = board;
    if (!Number.isInteger(rows) || !Number.isInteger(cols) || !Number.isInteger(mines))
        throw new UiError(ApiError.BoardParameters);
    if (rows < 1 || cols < 1 || rows > 100 || cols > 100 || rows * cols > 10000 || mines < 0 || mines >= rows * cols)
        throw new UiError(ApiError.BoardRange);
    if (typeof encodedCells !== "string" || encodedCells.length !== rows * cols)
        throw new UiError("invalidBoardLength");
    const cells = encodedCells.split("");
    const playerFlags = new Set();
    const candidates = new Set();
    if (board.candidates !== undefined) {
        if (!Array.isArray(board.candidates) || board.candidates.some(cell => !Number.isInteger(cell) || cell < 0 || cell >= cells.length))
            throw new UiError(ApiError.CellIndex);
        for (const cell of board.candidates) candidates.add(cell);
    }
    for (let cell = 0; cell < cells.length; ++cell) {
        const value = cells[cell];
        if (value === "F") {
            playerFlags.add(cell);
            cells[cell] = "?";
        } else if (value === "G") {
            candidates.add(cell);
            cells[cell] = "?";
        } else if (!/[0-8?MS]/.test(value)) {
            throw new UiError("invalidCellState");
        }
    }
    return { rows, cols, mines, cells: cells.join(""), clicks: null, playerFlags, candidates };
}

function selectBoardExport(text, message) {
    boardStringInput.value = text;
    boardStringInput.select();
    setLocalizedText(boardExportStatus, message);
}

byId("board-data").addEventListener("click", () => {
    boardStringInput.value = currentBoardString();
    boardStringInput.readOnly = mode === "play";
    setLocalizedText(byId("data-label"), mode === "play" ? "currentVisibleBoard" : "pasteableDraft");
    importBoardStringButton.hidden = mode !== "analysis";
    setLocalizedText(boardExportStatus);
    dataDialog.showModal();
});
byId("export-json").addEventListener("click", () =>
    selectBoardExport(currentBoardString(), "selectedJson"));
byId("export-davidnhill").addEventListener("click", () =>
    selectBoardExport(formatDavidBoardString(boardSnapshot(activeState())), "selectedDavid"));

importBoardStringButton.addEventListener("click", () => {
    if (mode !== "analysis" || operationBusy) return;
    try {
        openAnalysis(parseBoardString(boardStringInput.value), "importedBoard");
        dataDialog.close();
    } catch (error) {
        setLocalizedText(boardExportStatus, "importFailed", localizedError(error));
    }
});

document.addEventListener("paste", (event) => {
    if (mode !== "analysis" || operationBusy || document.querySelector("dialog[open]")) return;
    const target = event.target;
    if (target.isContentEditable || target.closest?.("input, textarea, select")) return;
    if (!boardElement.contains(target) && !boardElement.matches(":hover")) return;
    const text = event.clipboardData?.getData("text/plain");
    if (!text) return;
    event.preventDefault();
    try {
        openAnalysis(parseBoardString(text), "importedBoard");
    } catch (error) {
        setMessage(boardMessage, "importFailed", "error", localizedError(error));
    }
});
window.addEventListener("resize", resizeBoard);
byId("play-mode").addEventListener("change", () => openPlay());
byId("analysis-mode").addEventListener("change", () => openAnalysis());
cellEditor.addEventListener("click", event => {
    const key = event.target.closest("button[data-value]");
    if (!key) return;
    analysisBrush = analysisBrush === key.dataset.value ? null : key.dataset.value;
    render();
});
byId("play-until-no-safe").addEventListener("click", playUntilNoSafe);
analysisButton.addEventListener("click", () => {
    if (thrpController) return thrpController.abort();
    if (search.controller || !isEfficiency()) return requestSearch();
    return requestThrPAnalysis(thrpSnapshot(activeState()));
});
byId("thrp-form").addEventListener("submit", event => {
    event.preventDefault();
    thrpDialog.close();
    requestThrPAnalysis(thrpSnapshot(activeState(), byId("thrp-clicks").valueAsNumber));
});
thrpDetailsButton.addEventListener("click", () => requestThrPAnalysis(thrpDetailsRequest, true));

document.addEventListener("keydown", (event) => {
    if (mode === "reviewer") return reviewer.key(event);
    if (operationBusy || document.querySelector("dialog[open]") || event.repeat || event.ctrlKey || event.altKey || event.metaKey)
        return;
    if (mode === "analysis") {
        const cell = cellFromTarget(event.target);
        if (event.key.startsWith("Arrow")) {
            if (cell < 0) return;
            const { rows, cols } = analysisState;
            let target = cell;
            if (event.key === "ArrowLeft" && cell % cols > 0) --target;
            else if (event.key === "ArrowRight" && cell % cols < cols - 1) ++target;
            else if (event.key === "ArrowUp" && cell >= cols) target -= cols;
            else if (event.key === "ArrowDown" && cell < (rows - 1) * cols) target += cols;
            event.preventDefault();
            const button = cellButton(target);
            if (target !== cell) button.click();
            button.scrollIntoView({ block: "nearest", inline: "nearest" });
            return;
        }
        const key = event.key.toUpperCase();
        if (!/^[0-8HSMG]$/.test(key) || event.target.isContentEditable ||
            event.target.closest("input:not(#analysis-mode), select, textarea"))
            return;
        const target = hoveredCell >= 0 ? hoveredCell : cell === selectedCell ? cell : -1;
        if (target < 0) return;
        event.preventDefault();
        const previous = analysisState.cells;
        editAnalysisCells([target], key === "H" ? "?" : key);
        finishAnalysisEdit(previous, key === "G");
        return;
    }
    if (event.code !== "Space" || event.target.closest("input, select, textarea, [contenteditable=true], button:not(.cell)"))
        return;
    event.preventDefault();
    if (effDifficulty === playDifficulty && efficiencyThreshold()) {
        showNewGame();
        newForm.requestSubmit();
    } else {
        startNewGame(playState.rows, playState.cols, playState.mines);
    }
});

startNewGame(...presets.advanced);
reviewer.fromLocation();
