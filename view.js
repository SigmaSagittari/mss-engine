function textElement(tag, text, className) {
    const element = document.createElement(tag);
    if (className) element.className = className;
    element.textContent = text;
    return element;
}

function updateText(element, text) {
    const node = element.firstChild;
    if (!(node instanceof Text) || node !== element.lastChild) {
        element.textContent = text;
        return;
    }
    const previous = node.data;
    if (previous === text) return;
    const { anchorNode, anchorOffset, focusNode, focusOffset } = getSelection();
    if (!previous || (anchorNode !== node && focusNode !== node)) {
        node.data = text;
        return;
    }
    // 按选区端点分段，先插入新字再删旧字，让浏览器移动端点并继续拖选。
    const anchor = anchorNode === node ? anchorOffset : 0;
    const focus = focusNode === node ? focusOffset : 0;
    let end = previous.length;
    let nextEnd = text.length;
    for (const start of [Math.max(anchor, focus), Math.min(anchor, focus), 0]) {
        const nextStart = start === previous.length ? text.length : Math.min(start, text.length);
        const replacement = text.slice(nextStart, nextEnd);
        if (previous.slice(start, end) !== replacement) {
            node.insertData(start, replacement);
            node.deleteData(start + replacement.length, end - start);
        }
        end = start;
        nextEnd = nextStart;
    }
}

function setLocalizedText(element, key = "", ...args) {
    if (key) translatedText.set(element, [key, args]);
    else translatedText.delete(element);
    updateText(element, key ? tr(key, ...args) : "");
}

function setMessage(element, key = "", kind = "", ...args) {
    element.hidden = !key;
    setLocalizedText(element, key, ...args);
    element.className = `message ${kind}`;
}

function setErrorMessage(element, error) {
    const message = localizedError(error);
    setMessage(element, message.key, "error", ...message.args);
}

function currentBoardString() {
    const state = activeState();
    const board = boardSnapshot(state);
    if (state.candidates) board.candidates = [...state.candidates];
    return JSON.stringify(board);
}

const playStats = byId("play-stats");
let playTimeTimer;

function renderPlayTime() {
    clearTimeout(playTimeTimer);
    if (playStats.hidden) return;
    const { startedAt, finishedAt } = playState;
    const elapsed = startedAt === null ? 0 : (finishedAt ?? performance.now()) - startedAt;
    updateText(byId("play-time"), numberText(elapsed / 1000, { style: "unit", unit: "second", minimumFractionDigits: 3, maximumFractionDigits: 3 }));
    if (startedAt !== null && finishedAt === undefined)
        playTimeTimer = setTimeout(renderPlayTime, 100);
}

function renderControls(state) {
    const playing = mode === "play";
    const finished = playing && (state.lost || state.won);
    byId("review-open").hidden = !isEfficiency() || !finished || !state.reviewSteps?.length;
    byId("review-mode").disabled = operationBusy || !isEfficiency();
    playStats.hidden = !playing || finished;
    if (!playStats.hidden) updateText(byId("play-clicks"), numberText(state.clicks));
    renderPlayTime();
    if (operationBusy || finished)
        boardPresses.clear();
    updatePressedCells();
    byId("play-mode").checked = playing;
    byId("analysis-mode").checked = mode === "analysis";
    for (const id of ["play-mode", "analysis-mode", "open-settings", "new-game", "board-data"])
        byId(id).disabled = operationBusy;
    const reviewing = mode === "reviewer";
    boardElement.inert = operationBusy || reviewing;
    byId("new-game").hidden = !playing;
    const autoPlay = byId("play-until-no-safe");
    autoPlay.hidden = !playing;
    autoPlay.disabled = operationBusy || finished;
    environment.disabled = operationBusy;
    thrpDetailsButton.disabled = operationBusy || finished;
    byId("board-status").textContent = tr(reviewing ? "reviewer" : playing ? state.lost ? "gameOver" : state.won ? "victory" : "playBoard" : "analysisDraft");
    const boardMeta = byId("board-meta");
    boardMeta.hidden = playing;
    if (!playing) boardMeta.textContent = reviewing ? reviewer.seed : tr("boardDimensions", state.cols, state.rows, state.mines);
    const remaining = state.mines - state.playerFlags.size;
    byId("mine-counter").textContent = playing ? tr("boardDimensions", state.cols, state.rows, remaining) : tr("remainingMines", remaining);
    cellEditor.hidden = mode !== "analysis";
    if (mode === "analysis") {
        cellEditor.disabled = operationBusy;
        for (const key of cellEditor.querySelectorAll("[data-value]"))
            key.setAttribute("aria-pressed", String(key.dataset.value === analysisBrush));
    }
}

// 搜索每次返回完整候选集。旧招、新招和两次预览涉及的格子各绘制一次。
function showSearchUpdate(previousMoves) {
    const state = activeState();
    const changed = new Set(previousMoves.keys());
    for (const cell of search.moves.keys()) changed.add(cell);
    addPreviewCells(changed, candidateView.preview);
    prepareCandidates(state);
    addPreviewCells(changed, candidateView.preview);
    renderCandidateList(state);
    redrawCells(changed);
    updateDetailSelection();
    renderSearchPanel();
}

function renderProbabilities() {
    redrawCells(mountedCells.keys());
    renderLayoutCount();
}

function render() {
    const state = activeState();
    if (!state) return;
    prepareCandidates(state);
    renderControls(state);
    renderCandidateList(state);
    layoutBoard(state);
    drawViewport(true);
    renderThrPResult();
    renderSearchPanel();
}
