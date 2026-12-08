const longPressFlag = document.getElementById("long-press-flag");
const longPressDuration = document.getElementById("long-press-duration");
longPressDuration.addEventListener("change", () => {
    if (longPressDuration.validity.valid)
        longPressDuration.defaultValue = longPressDuration.value;
    else
        longPressDuration.value = longPressDuration.defaultValue;
});

function cellFromTarget(target) {
    const button = target?.closest(".cell");
    return button ? Number(button.dataset.cell) : -1;
}

function selectAnalysisCell(cell) {
    if (mode !== "analysis" || hoveredCell === cell) return;
    if (hoveredCell >= 0) boardElement.children[hoveredCell].classList.remove("hovered");
    hoveredCell = cell;
    if (hoveredCell >= 0) boardElement.children[hoveredCell].classList.add("hovered");
}

function activateBoardCell(cell, flag = false) {
    if (cell < 0 || operationBusy || (mode === "play" && (playState.lost || playState.won)))
        return;
    if (flag) {
        const value = activeState().cells[cell];
        if (mode === "analysis" ? !/[0-8]/.test(value) : value === "?")
            toggleFlag(cell);
    } else if (mode === "play") {
        activatePlayCell(cell);
    } else {
        if (candidateFilterCell === cell) {
            clearCandidateFilter();
        } else if (selectedCell === cell) {
            clearBoardSelection();
        } else {
            filterCandidatesAt(cell);
            selectedCell = cell;
        }
        // 鼠标按下时已清除焦点，撤选时只保留键盘留在棋盘中的焦点。
        if (selectedCell === cell || boardElement.contains(document.activeElement))
            boardElement.children[cell].focus({ preventScroll: true });
        render();
        updateDetailSelection();
    }
}

function clearBoardPress(pointerId) {
    const press = boardPresses.get(pointerId);
    if (press) {
        clearTimeout(press.timer);
        boardPresses.delete(pointerId);
        updatePressedCells();
    }
    return press;
}

function scheduleBoardFlag(pointerId, press) {
    const remaining = Math.ceil(press.flagAt - performance.now());
    press.timer = setTimeout(() => {
        if (boardPresses.get(pointerId) !== press)
            return;
        if (performance.now() < press.flagAt) {
            scheduleBoardFlag(pointerId, press);
            return;
        }
        clearBoardPress(pointerId);
        if (mode !== "analysis" || press.cell === press.startCell)
            activateBoardCell(press.cell, true);
    }, Math.min(remaining, 0x7fffffff));
}

function paintBoardPress(press, event) {
    const { left, top, width, height } = boardElement.firstElementChild.getBoundingClientRect();
    const targets = new Set();
    const add = (x, y) => {
        const cell = cellFromTarget(document.elementFromPoint(x, y));
        if (cell >= 0) targets.add(cell);
    };
    // 按格子边界分段，补齐相邻指针采样点之间经过的格子。
    for (const point of [...(event.getCoalescedEvents?.() ?? []), event]) {
        const { x, y } = press;
        const { clientX, clientY } = point;
        const cuts = [1];
        for (const [start, end, origin, size] of [[x, clientX, left, width], [y, clientY, top, height]]) {
            const first = Math.floor((Math.min(start, end) - origin) / size) + 1;
            const last = Math.max(start, end);
            for (let edge = origin + first * size; edge < last; edge += size)
                cuts.push((edge - start) / (end - start));
        }
        cuts.sort((a, b) => a - b);
        let last = 0;
        for (const cut of cuts) {
            if (cut === last) continue;
            const middle = (last + cut) / 2;
            add(x + (clientX - x) * middle, y + (clientY - y) * middle);
            last = cut;
        }
        add(clientX, clientY);
        press.x = clientX;
        press.y = clientY;
    }

    const firstEdit = !press.changed;
    const flagCount = analysisState.playerFlags.size;
    if (press.touched)
        for (const cell of press.touched) targets.delete(cell);
    const changed = editAnalysisCells(targets, press.brush, firstEdit);
    if (!changed.length) return;
    press.changed = true;
    if (press.touched)
        for (const cell of changed) press.touched.add(cell);
    if (firstEdit || flagCount !== analysisState.playerFlags.size)
        render();
    else
        for (const cell of changed)
            updateCell(boardElement.children[cell], cell, analysisState);
}

function beginBoardPress(event) {
    if ((event.button !== 0 && event.button !== 2) || !boardElement.contains(event.target))
        return;
    const cell = cellFromTarget(event.target);
    if (cell < 0 || operationBusy || (mode === "play" && (playState.lost || playState.won)))
        return;
    event.preventDefault();
    document.activeElement.blur();
    if (event.button === 2) {
        activateBoardCell(cell, true);
        return;
    }
    if (mode === "analysis" && analysisBrush !== null) {
        const press = { brush: analysisBrush, before: analysisState.cells, changed: false, x: event.clientX, y: event.clientY };
        if (press.brush === "G") press.touched = new Set();
        boardPresses.set(event.pointerId, press);
        boardElement.setPointerCapture(event.pointerId);
        paintBoardPress(press, event);
        return;
    }
    const flagAt = longPressFlag.checked ? event.timeStamp + longPressDuration.valueAsNumber : Infinity;
    const press = { startCell: cell, cell, flagAt, timer: undefined };
    boardPresses.set(event.pointerId, press);
    if (Number.isFinite(flagAt))
        scheduleBoardFlag(event.pointerId, press);
    updatePressedCells();
}

function finishBoardPress(event) {
    if (event.button !== 0)
        return;
    const press = clearBoardPress(event.pointerId);
    if (!press)
        return;
    if (press.brush) {
        paintBoardPress(press, event);
        finishAnalysisEdit(press.before, press.touched?.size > 0);
        return;
    }
    const cell = cellFromTarget(document.elementFromPoint(event.clientX, event.clientY));
    if (mode === "analysis" && cell !== press.startCell)
        return;
    activateBoardCell(cell, event.timeStamp >= press.flagAt);
}

boardElement.addEventListener("mouseenter", event => {
    const cell = cellFromTarget(event.target);
    if (cell >= 0) selectAnalysisCell(cell);
}, true);
boardElement.addEventListener("mouseleave", event => {
    if (cellFromTarget(event.target) === hoveredCell) selectAnalysisCell(-1);
}, true);
boardElement.addEventListener("contextmenu", event => {
    if (cellFromTarget(event.target) >= 0) event.preventDefault();
});
boardElement.addEventListener("pointerdown", beginBoardPress);
document.addEventListener("pointerup", finishBoardPress);
document.addEventListener("pointermove", (event) => {
    // 鼠标按住一个键再按另一个键时，浏览器用 pointermove 报告按键变化。
    if ((event.button === 0 && (event.buttons & 1)) || (event.button === 2 && (event.buttons & 2)))
        beginBoardPress(event);
    else if (event.button === 0)
        finishBoardPress(event);

    const press = boardPresses.get(event.pointerId);
    if (!operationBusy && mode === "analysis")
        selectAnalysisCell(cellFromTarget(press?.brush ? document.elementFromPoint(event.clientX, event.clientY) : event.target));
    if (!press)
        return;
    if (press.brush) {
        paintBoardPress(press, event);
        return;
    }
    const cell = cellFromTarget(document.elementFromPoint(event.clientX, event.clientY));
    if (press.cell !== cell) {
        press.cell = cell;
        updatePressedCells();
    }
});
document.addEventListener("pointercancel", (event) => {
    const press = clearBoardPress(event.pointerId);
    if (press?.brush) finishAnalysisEdit(press.before, press.touched?.size > 0);
});
window.addEventListener("blur", () => {
    const strokes = [...boardPresses.values()];
    boardPresses.clear();
    clearPressedCells();
    for (const press of strokes)
        if (press.brush) finishAnalysisEdit(press.before, press.touched?.size > 0);
});
boardElement.addEventListener("click", (event) => {
    // 指针事件已经处理棋盘操作，这里接收键盘和程序触发的点击。
    if (event.detail === 0)
        activateBoardCell(cellFromTarget(event.target));
});

const newDialog = document.getElementById("new-dialog");
const dataDialog = document.getElementById("data-dialog");
const thrpDialog = document.getElementById("thrp-dialog");
const rowsInput = document.getElementById("rows");
const colsInput = document.getElementById("cols");
const minesInput = document.getElementById("mines");
const newForm = document.getElementById("new-form");
const effInput = document.getElementById("eff-znt");
const effDom = document.getElementById("eff-dom");
const effWarning = document.getElementById("eff-znt-warning");
const effInfo = document.getElementById("eff-znt-info");
const effProgress = document.getElementById("eff-progress");
const reuseSeed = document.getElementById("reuse-seed");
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
    const showProgress = () => {
        setLocalizedText(effProgress, "effProgress", attempts, domCalls);
    };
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

document.getElementById("new-game").addEventListener("click", showNewGame);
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
document.getElementById("open-znt").addEventListener("click", () => {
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
    if (effInput.value)
        return generateNewGame(size, level, seed, effInput.value, effDom.checked);
    newDialog.close();
    playDifficulty = level;
    startNewGame(...size, seed);
});
document.getElementById("open-settings").addEventListener("click", () => settingsDialog.showModal());
const language = document.getElementById("language");
language.addEventListener("change", () => {
    applyLanguage(language.value);
    updateEffForm();
    render();
});
applyLanguage(language.value);
let settingsBackdropPointer = null;
for (const type of ["pointerdown", "pointerup"]) settingsDialog.addEventListener(type, event => {
    const bounds = settingsDialog.getBoundingClientRect();
    const outside = event.target === settingsDialog && event.button === 0 &&
        (event.clientX < bounds.left || event.clientX >= bounds.right || event.clientY < bounds.top || event.clientY >= bounds.bottom);
    settingsBackdropPointer = outside && (type === "pointerdown" || settingsBackdropPointer === event.pointerId) ? event.pointerId : null;
});
settingsDialog.addEventListener("click", event => {
    if (event.target === settingsDialog && event.detail > 0 && settingsBackdropPointer !== null) settingsDialog.close();
    settingsBackdropPointer = null;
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

document.getElementById("board-data").addEventListener("click", () => {
    boardStringInput.value = currentBoardString();
    boardStringInput.readOnly = mode === "play";
    const dataLabel = document.getElementById("data-label");
    dataLabel.dataset.i18n = mode === "play" ? "currentVisibleBoard" : "pasteableDraft";
    dataLabel.textContent = tr(dataLabel.dataset.i18n);
    importBoardStringButton.hidden = mode !== "analysis";
    setLocalizedText(boardExportStatus);
    dataDialog.showModal();
});
document.getElementById("export-json").addEventListener("click", () =>
    selectBoardExport(currentBoardString(), "selectedJson"));
document.getElementById("export-davidnhill").addEventListener("click", () =>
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
window.addEventListener("resize", render);
for (const input of [probabilityDisplay, shapeAlgo]) input.addEventListener("change", () => {
    clearThrPResult();
    scheduleProbabilityUpdate(true);
    if (input === shapeAlgo && mode === "analysis" && selectedCell >= 0) requestDetail(selectedCell);
    render();
});
const thrpStrategy = document.getElementById("thrp-strategy");
function updateThrPStrategy() {
    document.getElementById("thrp-nn-hint").hidden = thrpStrategy.value !== "nn";
}
thrpStrategy.addEventListener("change", () => {
    clearThrPResult();
    updateThrPStrategy();
    render();
});
updateThrPStrategy();

function updatePolicySettings() {
    document.getElementById("brute-settings").hidden = !bruteEnabled.checked;
    document.getElementById("endgame-max-threads-row").hidden = !endgameMultithread.checked;
    for (const input of [endgameCandidateLimit, endgameCheckAllMoves, endgameMultithread]) input.disabled = !bruteEnabled.checked;
    endgameMaxThreads.disabled = !bruteEnabled.checked || !endgameMultithread.checked;
}
for (const input of [coordinateDisplay, cellSizeSetting]) input.addEventListener("change", render);
for (const input of [templatePrefix, ltrEventLimit, policyNodeBudget, bruteEnabled, endgameCandidateLimit, endgameCheckAllMoves, endgameMultithread, endgameMaxThreads, ...searchWidths]) input.addEventListener("change", () => {
    search.clear();
    clearThrPResult();
    updatePolicySettings();
    if ((input === templatePrefix || input === ltrEventLimit) && mode === "analysis" && selectedCell >= 0) requestDetail(selectedCell);
    render();
});
bruteEnabled.checked = Number(endgameCandidateLimit.value) > 0;
endgameCheckAllMoves.value = endgameCheckAllMoves.dataset.all === "checked" ? "all" : "best";
updatePolicySettings();
document.getElementById("play-mode").addEventListener("change", () => openPlay());
document.getElementById("analysis-mode").addEventListener("change", () => openAnalysis());
cellEditor.addEventListener("click", event => {
    const key = event.target.closest("button[data-value]");
    if (!key) return;
    analysisBrush = analysisBrush === key.dataset.value ? null : key.dataset.value;
    render();
});
document.getElementById("play-until-no-safe").addEventListener("click", playUntilNoSafe);
analysisGoal.addEventListener("change", () => {
    search.clear();
    clearThrPResult();
    render();
});
analysisButton.addEventListener("click", () => {
    if (thrpController) {
        thrpController.abort();
        return;
    }
    if (search.controller || analysisGoal.value === "winrate") return requestSearch();
    return requestThrPAnalysis(thrpSnapshot(activeState().clicks));
});
document.getElementById("thrp-form").addEventListener("submit", event => {
    event.preventDefault();
    thrpDialog.close();
    requestThrPAnalysis(thrpSnapshot(document.getElementById("thrp-clicks").valueAsNumber));
});
thrpDetailsButton.addEventListener("click", () => requestThrPAnalysis(thrpDetailsRequest, true));

document.addEventListener("keydown", (event) => {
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
            if (target !== cell) boardElement.children[target].click();
            boardElement.children[target].scrollIntoView({ block: "nearest", inline: "nearest" });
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
    if (event.code !== "Space")
        return;
    if (event.target.closest("input, select, textarea, [contenteditable=true], button:not(.cell)"))
        return;
    event.preventDefault();
    const size = [playState.rows, playState.cols, playState.mines];
    if (effDifficulty === playDifficulty && effInput.value) {
        showNewGame();
        newForm.requestSubmit();
    } else {
        startNewGame(...size);
    }
});

startNewGame(...presets.advanced);
