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

function updateGameForm() {
    const busy = !!effGeneration;
    customSettings.hidden = difficulty.value !== "custom";
    customSettings.disabled = customSettings.hidden || busy;
    minesInput.max = Math.max(0, rowsInput.valueAsNumber * colsInput.valueAsNumber - 1);
    for (const control of [difficulty, effInput, rngSeedInput, newForm.querySelector('[type="submit"]')])
        control.disabled = busy;
    reuseSeed.disabled = busy || !playState.seed;
    effDom.disabled = busy || !customSettings.hidden;
}

function efficiencyThreshold() {
    return isEfficiency() ? effInput.value : "";
}

function updateEffInputFeedback() {
    effInput.setCustomValidity(effInput.value && !(effInput.valueAsNumber > 0) ? tr("invalidEffInput") : "");
    effInfo.hidden = effDifficulty === "custom";
    effWarning.hidden = !(effInput.valueAsNumber > effDefaults[effDifficulty]);
}

function updateEffForm() {
    if (effDifficulty !== difficulty.value) {
        effDifficulty = difficulty.value;
        effDom.checked = effDifficulty === "beginner";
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
    setGeneration(null);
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
});
newForm.addEventListener("submit", event => {
    event.preventDefault();
    if (effGeneration) return;
    const level = difficulty.value;
    const size = presets[level] || [rowsInput.valueAsNumber, colsInput.valueAsNumber, minesInput.valueAsNumber];
    const seed = parseRngSeed(rngSeedInput.value);
    const threshold = efficiencyThreshold();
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
