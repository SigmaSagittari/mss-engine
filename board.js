import {tr} from "./i18n.js?t=1798739852";
import {byId, textElement} from "./view.js?t=1798739852";

const boardElement = byId("board");
const coordinateDisplay = byId("coordinate-display");
const probabilityDisplay = byId("probability-display");
const cellSizeSetting = byId("cell-size");
const longPressFlag = byId("long-press-flag");
const longPressDuration = byId("long-press-duration");
const boardPresses = new Map();
let selectedCell = -1, hoveredCell = -1;
let mode, state, activate;
function activeState() { return state; }

// 邻格掩码按盘内行优先位序绘制。
export function neighbors(cell, {rows, cols}) {
    const y = Math.floor(cell / cols), x = cell % cols, cells = [];
    for (let r = Math.max(0, y - 1); r <= Math.min(rows - 1, y + 1); ++r)
        for (let c = Math.max(0, x - 1); c <= Math.min(cols - 1, x + 1); ++c)
            if (r !== y || c !== x) cells.push(r * cols + c);
    return cells;
}

export function displayBoard(nextMode, nextState, handler) {
    if (mode !== nextMode) cancelPresses();
    mode = nextMode;
    state = nextState;
    selectedCell = state?.selected ?? -1;
    if (mode !== "analysis") hoveredCell = -1;
    activate = handler;
    if (state) {
        layoutBoard(state);
        drawViewport(true);
    }
}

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

export function cellCoordinate(cell, state) {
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

export function cellButton(cell) {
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

export function drawViewport(refresh = false) {
    const state = activeState();
    selectedCell = state?.selected ?? -1;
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

function redrawCells(cells, brush) {
    const state = activeState();
    for (const cell of cells) {
        const button = mountedCells.get(cell);
        if (button) paintCell(button, cell, state, brush);
    }
}

function clearPressedCells() {
    for (const cell of pressedCells) mountedCells.get(cell)?.classList.remove("open");
    pressedCells.clear();
}

function updatePressedCells() {
    clearPressedCells();
    if (mode !== "play" || !state || state.finished) return;
    for (const { cell } of boardPresses.values()) {
        if (cell < 0) continue;
        const value = state.cells[cell];
        const targets = value >= "1" && value <= "8" ? neighbors(cell, state) : [cell];
        for (const target of targets) {
            if (state.cells[target] !== "?" || state.playerFlags.has(target)) continue;
            pressedCells.add(target);
            mountedCells.get(target)?.classList.add("open");
        }
    }
}

function selectAnalysisCell(cell) {
    if (mode !== "analysis" || hoveredCell === cell) return;
    if (cell >= 0 && document.activeElement?.matches(".cell")) document.activeElement.blur();
    mountedCells.get(hoveredCell)?.classList.remove("hovered");
    hoveredCell = cell;
    mountedCells.get(cell)?.classList.add("hovered");
}

boardElement.addEventListener("keydown", event => {
    if (mode !== "play" || event.key !== "Tab" || event.altKey || event.ctrlKey || event.metaKey) return;
    const next = cellFromTarget(event.target) + (event.shiftKey ? -1 : 1);
    if (next < 0 || next >= state.cells.length || mountedCells.has(next)) return;
    event.preventDefault();
    cellButton(next).focus();
});
boardScroll.addEventListener("scroll", () => drawViewport());
window.addEventListener("scroll", () => drawViewport());
new ResizeObserver(() => drawViewport()).observe(boardScroll);

window.addEventListener("resize", resizeBoard);

function paintCell(button, cell, state, brush) {
    // 拖动时直接传入画笔，滚动或分析结果刷新时才需要查找。
    if (!brush && mode === "analysis" && boardPresses.size) {
        for (const press of boardPresses.values())
            if (press.targets?.has(cell)) brush = press.brush;
    }
    const writing = brush && brush !== "G" && brush !== "flag";
    const value = writing ? brush : state.cells[cell];
    const revealed = value >= "0" && value <= "8";
    const hidden = value === "?";
    if (revealed && brush === "flag") brush = null;
    let flagged = state.playerFlags.has(cell);
    if (brush === "flag") flagged = !flagged;
    if (writing && revealed) flagged = false;
    const move = brush ? null : state.preview;
    const target = move?.cell === cell;
    const addFlag = move?.addFlags?.includes(cell);
    const removeFlag = move?.removeFlags?.includes(cell);
    const score = brush ? null : state.scores?.get(cell);
    const probabilities = state.finished || brush === "?" ? null : state.probability?.mineProbability;
    let classes = "cell", text = "", detail = "", title = "";
    let label = cellPosition(cell, state);
    if (mode === "analysis" && state.candidates.has(cell) !== (brush === "G")) {
        classes += " analysis-goal";
        label = tr("cellDescription", label, tr("candidate"));
    }
    if (revealed || pressedCells.has(cell)) classes += " open";
    if (value >= "1" && value <= "8") classes += " number-" + value;
    if (value === "S") classes += " forced-safe";
    if (value === "M") classes += " forced-mine";
    if (addFlag) classes += " thrp-flag";
    if (removeFlag) classes += " thrp-unflag";

    if (state.skins?.has(cell)) classes += " " + state.skins.get(cell);
    if (flagged && state.layout && state.layout[cell] === "0") classes += " wrong";
    if (addFlag) text = "";
    else if (flagged) {
        classes += " flagged";
        text = "⚑";
    } else if (value === "*") {
        classes += cell === state.lostCell ? " mine hit-mine" : " mine";
        text = "✹";
    } else if (score) {
        classes += " analysis-candidate";
        text = score.text;
        title = score.title;
        detail = score.detail;
    } else if (hidden && probabilityDisplay.checked && probabilities?.[cell] != null) {
        const probability = probabilities[cell];
        classes += " probability-cell";
        if (probability === 0) classes += " prob-safe";
        if (probability === 1) classes += " prob-mine";
        const percent = (probability * 100).toFixed(1);
        text = percent === "100.0" ? "100" : percent;
    } else if (!hidden && value !== "0") text = value;

    if (mode === "analysis" && selectedCell === cell) classes += " selected";
    if (mode === "analysis" && hoveredCell === cell) classes += " hovered";
    if (target || state.best?.has(cell)) classes += " analysis-best";
    if (mode === "play" && state.firstMove && hidden && state.effOpening?.has(cell)) {
        classes += " eff-opening";
        label = tr("cellDescription", label, tr("recommendedOpening"));
    }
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
    return cell >= 0 && state && !state.finished;
}

function activateBoardCell(cell, flag = false) {
    if (canPressCell(cell)) activate(cell, flag);
}

function clearBoardPress(pointerId, cancelled = false) {
    const press = boardPresses.get(pointerId);
    if (press) {
        clearTimeout(press.timer);
        boardPresses.delete(pointerId);
        if (cancelled && press.targets) redrawCells(press.targets);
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
        activateBoardCell(press.cell, true);
    }, Math.min(remaining, 0x7fffffff));
}

function paintBoardPress(press, event) {
    const {left, top, width, height} = cellButton(0).getBoundingClientRect();
    const added = [];
    let hovered;
    const add = (x, y) => {
        hovered = cellFromTarget(document.elementFromPoint(x, y));
        if (hovered < 0) return;
        press.cell = hovered;
        if (press.targets.has(hovered)) return;
        press.targets.add(hovered);
        added.push(hovered);
    };
    // 按格子边界分段，补齐相邻指针采样点之间经过的格子。
    for (const {clientX, clientY} of [...(event.getCoalescedEvents?.() ?? []), event]) {
        const {x, y} = press;
        const cuts = [0, 1];
        for (const [start, end, origin, size] of [[x, clientX, left, width], [y, clientY, top, height]]) {
            const first = Math.floor((Math.min(start, end) - origin) / size) + 1;
            for (let edge = origin + first * size; edge < Math.max(start, end); edge += size)
                cuts.push((edge - start) / (end - start));
        }
        if (cuts.length > 2) cuts.sort((a, b) => a - b);
        for (let i = 1; i < cuts.length; ++i) {
            if (cuts[i] === cuts[i - 1]) continue;
            const middle = (cuts[i - 1] + cuts[i]) / 2;
            add(x + (clientX - x) * middle, y + (clientY - y) * middle);
        }
        add(clientX, clientY);
        press.x = clientX;
        press.y = clientY;
    }
    redrawCells(added, press.brush);
    selectAnalysisCell(hovered);
}

function beginBoardPress(event) {
    if ((event.button !== 0 && event.button !== 2) || !boardElement.contains(event.target))
        return;
    const cell = cellFromTarget(event.target);
    if (!canPressCell(cell)) return;
    event.preventDefault();
    document.activeElement.blur();
    if (event.button === 2) return activateBoardCell(cell, true);
    if (mode === "analysis" && state.brush) {
        const press = {cell, brush:state.brush, targets:new Set([cell]), x:event.clientX, y:event.clientY};
        boardPresses.set(event.pointerId, press);
        boardElement.setPointerCapture(event.pointerId);
        redrawCells(press.targets, press.brush);
        return;
    }
    const flagAt = mode === "play" && longPressFlag.checked ? event.timeStamp + longPressDuration.valueAsNumber : Infinity;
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
    if (press.targets) {
        paintBoardPress(press, event);
        return activate(press.cell, false, press);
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
    if (!press) return;
    if (press.targets) return paintBoardPress(press, event);
    const cell = cellFromTarget(document.elementFromPoint(event.clientX, event.clientY));
    if (press.cell !== cell) {
        press.cell = cell;
        updatePressedCells();
    }
});
function cancelPresses() {
    for (const id of boardPresses.keys()) clearBoardPress(id, true);
}
document.addEventListener("pointercancel", event => clearBoardPress(event.pointerId, true));
window.addEventListener("blur", cancelPresses);
boardElement.addEventListener("click", (event) => {
    // 指针事件已经处理棋盘操作，这里接收键盘和程序触发的点击。
    if (event.detail === 0)
        activateBoardCell(cellFromTarget(event.target));
});


export {hoveredCell};
