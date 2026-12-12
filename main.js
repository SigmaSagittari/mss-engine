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


// 复盘使用落子前的可见盘面。导入文件只读取导出器的数据段。
const reviewer = (() => {
    const get = name => document.getElementById("review-" + name);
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
    function timeline() {
        const counts = {};
        game.steps.forEach((step, index) => {
            const segment = get("track").children[index];
            segment.style.setProperty("--grade", colors[step.grade]);
            segment.title = (index + 1) + " · " + title(step.grade) + " · " + label(step);
            counts[step.grade] = (counts[step.grade] ?? 0) + 1;
        });
        const worst = ["Blunder", "Mistake", "Inaccurate"].find(key => counts[key]);
        get("legend").replaceChildren();
        for (const key of Object.keys(colors)) {
            if (!counts[key] && key.startsWith("review")) continue;
            const item = document.createElement("span");
            item.style.setProperty("--grade", colors[key]);
            item.textContent = title(key) + " " + (counts[key] ?? 0);
            if (key === worst) {
                const hint = document.createElement("button");
                hint.type = "button";
                hint.textContent = "?";
                hint.setAttribute("aria-label", tr("reviewCaution"));
                hint.onclick = () => hint.focus({ preventScroll: true });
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
                const playerFlags = Array.from(step.cells, (_, j) => step.playerFlags.has(j) ? "1" : "0").join("");
                const reviewAfter = Array.from(next.cells, (v,j) => next.playerFlags.has(j) ? "F" : v === "*" ? "?" : v).join("");
                const fields = {
                    ...analysisSnapshot(step), playerFlags, clicks: step.clicks,
                    algo: shapeAlgo.value, strategy: "nn", stopAfterProof: true, scoreTable: document.getElementById("thrp-score-table").value,
                    ...Object.fromEntries(Array.from(document.querySelectorAll('#settings-thrp input[type="number"][name]'), input => [input.name, input.value]))
                };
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
            timeline();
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
        clearBoardSelection();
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
            const strong = document.createElement("strong");
            strong.textContent = value;
            row.append(key, strong);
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
    const base = location.href.split("#")[0];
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
startNewGame(...presets.advanced);
reviewer.fromLocation();
