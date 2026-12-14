const boardScroll = boardElement.parentElement;
const boardArea = boardElement.closest(".game-area");
const rowLabels = byId("board-row-labels");
const columnLabels = byId("board-column-labels");
const mountedCells = new Map();
const pressedCells = new Set();
let boardRows = 0, boardCols = 0, cellSize = 0;
let viewport = null;

function letterLabel(index) {
    const letters = "ABEFGHJKMNPTVWXY";
    let label = "";
    for (let n = index + 1; n > 0; n = Math.floor((n - 1) / letters.length))
        label = letters[(n - 1) % letters.length] + label;
    return label;
}

function cellCoordinate(cell, state) {
    return letterLabel(Math.floor(cell / state.cols)) + (cell % state.cols + 1);
}

function cellPosition(cell, state) {
    return tr("cellPosition", cellCoordinate(cell, state));
}

function cellFromTarget(target) {
    const button = target?.closest(".cell");
    return button ? Number(button.dataset.cell) : -1;
}

function renderAxis(axis, count, label) {
    axis.hidden = !coordinateDisplay.checked;
    if (!axis.hidden && axis.childElementCount !== count)
        axis.replaceChildren(...Array.from({ length: count }, (_, index) => textElement("span", label(index))));
}

function layoutBoard({ rows, cols }) {
    renderAxis(rowLabels, rows, letterLabel);
    renderAxis(columnLabels, cols, index => index + 1);
    const available = boardArea.clientWidth - 60 - rowLabels.offsetWidth;
    const size = cellSizeSetting.value === "auto" ? Math.max(25, Math.min(38, Math.floor(available / cols))) : Number(cellSizeSetting.value);
    if (rows === boardRows && cols === boardCols && cellSize === size) return;
    if (rows !== boardRows || cols !== boardCols) {
        mountedCells.clear();
        boardElement.replaceChildren();
        boardRows = rows;
        boardCols = cols;
        boardElement.setAttribute("aria-rowcount", rows);
        boardElement.setAttribute("aria-colcount", cols);
    }
    viewport = null;
    cellSize = size;
    boardScroll.style.setProperty("--cell-size", size + "px");
    boardElement.style.gridTemplate = `repeat(${rows}, ${size}px) / repeat(${cols}, ${size}px)`;
}

// 格子沿用真实行列，滚动时保留交集内的按钮和当前焦点。
function createCell(cell) {
    const row = Math.floor(cell / boardCols) + 1, col = cell % boardCols + 1;
    const button = document.createElement("button");
    button.type = "button";
    button.dataset.cell = cell;
    button.setAttribute("role", "gridcell");
    button.setAttribute("aria-rowindex", row);
    button.setAttribute("aria-colindex", col);
    button.style.gridArea = row + " / " + col;
    mountedCells.set(cell, button);
    return button;
}

function cellButton(cell) {
    if (mountedCells.has(cell)) return mountedCells.get(cell);
    const button = createCell(cell);
    paintCell(button, cell, activeState());
    let next = boardElement.firstElementChild;
    while (next && Number(next.dataset.cell) < cell) next = next.nextElementSibling;
    boardElement.insertBefore(button, next);
    return button;
}

function resizeBoard() {
    const state = activeState();
    if (!state) return;
    layoutBoard(state);
    drawViewport();
}

function drawViewport(refresh = false) {
    const state = activeState();
    if (!state || !boardCols || state.cols !== boardCols || state.rows !== boardRows) return;
    const rect = boardElement.getBoundingClientRect();
    const clip = boardScroll.getBoundingClientRect();
    const x = rect.left + boardElement.clientLeft, y = rect.top + boardElement.clientTop;
    // 预留两格供滚动、轮廓和相邻格操作使用。纵向滚动可能发生在整个页面。
    const left = Math.max(0, Math.floor((Math.max(0, clip.left) - x) / cellSize) - 2);
    const right = Math.min(boardCols, Math.ceil((Math.min(innerWidth, clip.right) - x) / cellSize) + 2);
    const top = Math.max(0, Math.floor((Math.max(0, clip.top) - y) / cellSize) - 2);
    const bottom = Math.min(boardRows, Math.ceil((Math.min(innerHeight, clip.bottom) - y) / cellSize) + 2);
    if (viewport && viewport.left === left && viewport.right === right && viewport.top === top && viewport.bottom === bottom &&
        viewport.focus === document.activeElement && viewport.selected === selectedCell) {
        if (refresh) redrawCells(mountedCells.keys());
        return;
    }
    viewport = { left, right, top, bottom, focus: document.activeElement, selected: selectedCell };
    const last = state.cells.length - 1;
    const pinned = [0, last, cellFromTarget(document.activeElement), selectedCell].filter(i => i >= 0 && i <= last);
    const visible = cell => {
        const row = Math.floor(cell / boardCols), col = cell % boardCols;
        return row >= top && row < bottom && col >= left && col < right;
    };
    for (const [cell, button] of mountedCells) {
        if (!visible(cell) && !pinned.includes(cell)) {
            mountedCells.delete(cell);
            button.remove();
        } else if (refresh) paintCell(button, cell, state);
    }
    // 按行批量插入缺失的格子，保留原生 Tab 顺序。
    let next = boardElement.firstElementChild;
    const added = document.createDocumentFragment();
    for (let row = top; row < bottom; ++row) {
        for (let col = left; col < right; ++col) {
            const cell = row * boardCols + col;
            while (next && Number(next.dataset.cell) < cell) {
                if (added.childElementCount) boardElement.insertBefore(added, next);
                next = next.nextElementSibling;
            }
            if (mountedCells.has(cell)) continue;
            const button = createCell(cell);
            paintCell(button, cell, state);
            added.append(button);
        }
    }
    if (added.childElementCount) boardElement.insertBefore(added, next);
    for (const cell of pinned) if (!mountedCells.has(cell)) cellButton(cell);
}

function redrawCells(cells) {
    const state = activeState();
    for (const cell of cells) {
        const button = mountedCells.get(cell);
        if (button) paintCell(button, cell, state);
    }
}

function clearPressedCells() {
    for (const cell of pressedCells) mountedCells.get(cell)?.classList.remove("open");
    pressedCells.clear();
}

function updatePressedCells() {
    clearPressedCells();
    if (mode !== "play" || operationBusy || playState.lost || playState.won) return;
    for (const { cell } of boardPresses.values()) {
        const value = playState.cells[cell];
        const targets = value >= "1" && value <= "8" ? neighbors(cell, playState) : [cell];
        for (const target of targets) {
            if (playState.cells[target] !== "?" || playState.playerFlags.has(target)) continue;
            pressedCells.add(target);
            mountedCells.get(target)?.classList.add("open");
        }
    }
}

function selectAnalysisCell(cell) {
    if (mode !== "analysis" || hoveredCell === cell) return;
    mountedCells.get(hoveredCell)?.classList.remove("hovered");
    hoveredCell = cell;
    mountedCells.get(cell)?.classList.add("hovered");
}

boardElement.addEventListener("keydown", event => {
    if (mode !== "play" || event.key !== "Tab" || event.altKey || event.ctrlKey || event.metaKey) return;
    const next = cellFromTarget(event.target) + (event.shiftKey ? -1 : 1);
    if (next < 0 || next >= playState.cells.length || mountedCells.has(next)) return;
    event.preventDefault();
    cellButton(next).focus();
});
boardScroll.addEventListener("scroll", () => drawViewport());
window.addEventListener("scroll", () => drawViewport());
new ResizeObserver(() => drawViewport()).observe(boardScroll);

const actionNames = { [ThrPAction.Open]: "thrpOpen", [ThrPAction.Chord]: "thrpChord", [ThrPAction.Unflag]: "thrpUnflag" };

function paintCell(button, cell, state) {
    const value = state.cells[cell];
    const hidden = value === "?";
    const flagged = (hidden || mode !== "play") && state.playerFlags.has(cell);
    const move = candidateView.preview;
    const target = move?.cell === cell;
    const thrp = mode === "reviewer" || !!thrpResult;
    const chord = thrp && move?.kind === ThrPAction.Chord;
    const addFlag = chord && !flagged && move.addFlags.includes(cell);
    const removeFlag = chord && move.removeFlags.includes(cell);
    const score = hidden || value === "S" ? search.moves.get(cell) : null;
    const open = hidden || value === "S" ? candidateView.openMoves.get(cell) : null;
    let classes = "cell", text = "", detail = "", title = "";
    let label = cellPosition(cell, state);
    if (state.candidates?.has(cell)) {
        classes += " analysis-goal";
        label = tr("cellDescription", label, tr("candidate"));
    }
    if ((value >= "0" && value <= "8") || pressedCells.has(cell)) classes += " open";
    if (value >= "1" && value <= "8") classes += " number-" + value;
    if (value === "S") classes += " forced-safe";
    if (value === "M") classes += " forced-mine";
    if (addFlag) classes += " thrp-flag";
    if (removeFlag) classes += " thrp-unflag";

    if (flagged) {
        classes += " flagged";
        text = "⚑";
    } else if (value === "*") {
        classes += cell === state.lostCell ? " mine hit-mine" : " mine";
        text = "✹";
    } else if (score) {
        classes += " analysis-candidate";
        const pct = Number(score.value) * 100;
        detail = search.result.engine === SearchEngine.BruteForce ? tr("exact") : tr("moveDepth", score.depth);
        title = tr("moveScore", pct.toFixed(4), detail);
        label = tr("cellDescription", label, title);
        text = score.value === null ? "—" : pct.toFixed(1) + "%";
    } else if (open) {
        classes += " analysis-candidate";
        const network = mode === "reviewer" || thrpResult.engine === ThrPEngine.NN;
        text = network ? open.score.toFixed(1) : formatWeightedScore(open.score, true);
        if (!network && open.completedLayouts === thrpResult.rootEligible) detail = tr("exact");
    } else if (hidden && probabilityDisplay.checked && probabilities?.[cell] !== undefined) {
        const probability = probabilities[cell];
        classes += " probability-cell";
        if (probability === 0) classes += " prob-safe";
        if (probability === 1) classes += " prob-mine";
        const percent = (probability * 100).toFixed(1);
        text = percent === "100.0" ? "100" : percent;
    } else if (!hidden && value !== "0") text = value;

    if (mode === "analysis" && selectedCell === cell) classes += " selected";
    if (mode === "analysis" && hoveredCell === cell) classes += " hovered";
    if (target) classes += " analysis-best";
    if (mode === "play" && state.firstMove && hidden && state.effOpening?.has(cell)) {
        classes += " eff-opening";
        label = tr("cellDescription", label, tr("recommendedOpening"));
    }
    if (thrp && target) label = tr("cellDescription", label, tr(actionNames[move.kind]));
    else if (addFlag || removeFlag) label = tr("cellDescription", label, tr(addFlag ? "thrpFlag" : "thrpUnflag"));

    const tabIndex = mode === "play" || cell === Math.max(0, selectedCell) ? 0 : -1;
    if (button.className !== classes) button.className = classes;
    if (button.textContent !== text) button.textContent = text;
    if (button.tabIndex !== tabIndex) button.tabIndex = tabIndex;
    if (button.getAttribute("aria-label") !== label) button.setAttribute("aria-label", label);
    if (button.title !== title) {
        if (title) button.title = title;
        else button.removeAttribute("title");
    }
    if ((button.dataset.analysisDetail ?? "") !== detail) {
        if (detail) button.dataset.analysisDetail = detail;
        else delete button.dataset.analysisDetail;
    }
}

function canPressCell(cell) {
    return cell >= 0 && !operationBusy && !(mode === "play" && (playState.lost || playState.won));
}

function activateBoardCell(cell, flag = false) {
    if (!canPressCell(cell)) return;
    if (flag) {
        const value = activeState().cells[cell];
        if (mode === "analysis" ? !/[0-8]/.test(value) : value === "?")
            toggleFlag(cell);
    } else if (mode === "play") {
        activatePlayCell(cell);
    } else {
        if (candidateSelection.cell === cell) {
            clearCandidateFilter();
        } else if (selectedCell === cell) {
            selectedCell = -1;
        } else {
            filterCandidatesAt(cell);
            selectedCell = cell;
        }
        // 鼠标按下时已清除焦点，撤选时只保留键盘留在棋盘中的焦点。
        if (selectedCell === cell || boardElement.contains(document.activeElement))
            cellButton(cell).focus({ preventScroll: true });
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
    const { left, top, width, height } = cellButton(0).getBoundingClientRect();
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
    else redrawCells(changed);
}

function beginBoardPress(event) {
    if ((event.button !== 0 && event.button !== 2) || !boardElement.contains(event.target))
        return;
    const cell = cellFromTarget(event.target);
    if (!canPressCell(cell)) return;
    event.preventDefault();
    document.activeElement.blur();
    if (event.button === 2) return activateBoardCell(cell, true);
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
    if (!press) return;
    if (press.brush) return paintBoardPress(press, event);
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
