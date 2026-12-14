const candidateList = byId("candidate-list");
const candidateRows = byId("candidate-rows");
// 用户指定的筛选、选中与悬停跨搜索更新按招法匹配，显示内容只引用本次结果。
const candidateSelection = { cell: -1, chosen: null, hovered: null };
let candidateView;

function candidateKey(entry) {
    if (!entry.move) return `w/${entry.cell}`;
    const { kind, cell, addFlags, removeFlags } = entry.move;
    return `${kind}/${cell}/${addFlags.join(",")}/${removeFlags.join(",")}`;
}

function resetCandidateSelection() {
    candidateSelection.cell = -1;
    candidateSelection.chosen = null;
    candidateSelection.hovered = null;
}

function clearCandidateFilter() {
    selectedCell = -1;
    resetCandidateSelection();
}

function filterCandidatesAt(cell) {
    if (!activeState().candidates?.has(cell) || !candidateView.all.some(entry => (entry.move ?? entry).cell === cell)) return;
    resetCandidateSelection();
    candidateSelection.cell = cell;
}

function previewMove() {
    const entry = candidateView.byKey.get(candidateSelection.hovered) ?? candidateView.selected;
    return entry?.move ?? entry;
}

function addPreviewCells(cells, move) {
    if (!move) return;
    cells.add(move.cell);
    for (const cell of move.addFlags ?? []) cells.add(cell);
    for (const cell of move.removeFlags ?? []) cells.add(cell);
}

function hoverCandidate(key) {
    if (candidateSelection.hovered === key) return;
    candidateSelection.hovered = key;
    const previous = candidateView.preview;
    candidateView.preview = previewMove();
    if (candidateView.preview === previous) return;
    const cells = new Set();
    addPreviewCells(cells, previous);
    addPreviewCells(cells, candidateView.preview);
    redrawCells(cells);
}

function candidateMoveLabel(entry, state) {
    const move = entry.move ?? entry;
    const cell = cellCoordinate(move.cell, state);
    if (move.kind === ThrPAction.Chord) {
        const flags = [...move.addFlags, ...move.removeFlags].map(cell => cellCoordinate(cell, state));
        return flags.length ? `R-${flags.join("-")}/C-${cell}` : `C-${cell}`;
    }
    return `${move.kind === ThrPAction.Unflag ? "R" : "L"}-${cell}`;
}

function prepareCandidates(state) {
    const recommended = search.result?.recommended;
    const reviewing = mode === "reviewer";
    const all = reviewing ? state.moves ?? [] : thrpResult?.moves ?? [...search.moves.values()].sort((a, b) =>
        a.value === b.value ? (b.cell === recommended) - (a.cell === recommended) : (b.value ?? -Infinity) - (a.value ?? -Infinity));
    const network = reviewing || thrpResult?.engine === ThrPEngine.NN;
    const incomplete = entry => !network && thrpResult?.status === ThrPStatus.QueryLimit && entry.completedLayouts < thrpResult.rootEligible;
    const openMoves = new Map();
    for (const entry of all) {
        if (entry.move?.kind === ThrPAction.Open && entry.score !== null && !incomplete(entry))
            openMoves.set(entry.move.cell, entry);
    }

    const cell = candidateSelection.cell;
    let entries = cell < 0 ? all : all.filter(entry => (entry.move ?? entry).cell === cell);
    if (cell >= 0 && !entries.length) {
        clearCandidateFilter();
        entries = all;
    }
    const byKey = new Map();
    for (const entry of entries) {
        const key = candidateKey(entry);
        if (!byKey.has(key)) byKey.set(key, entry);
    }
    let selected = byKey.get(candidateSelection.chosen);
    if (!selected && !reviewing) selected = entries[0];
    if (!selected && reviewing && state.move) selected = byKey.get(candidateKey(state)) ?? state;
    candidateView = { all, entries, byKey, selected, openMoves, network, reviewing, incomplete };
    candidateView.preview = previewMove();
}

function renderCandidateList(state) {
    const { entries, selected, reviewing, network, incomplete } = candidateView;
    const engine = search.result?.engine;
    const safe = !thrpResult && engine === SearchEngine.Safe;
    candidateList.hidden = !entries.length;
    candidateRows.classList.toggle("winrate", !reviewing && !thrpResult && !safe);
    setLocalizedText(candidateRows.firstElementChild.firstElementChild, network ? "networkScore" : "score");
    // 只在写入前读一次选区，避免逐格读写交替触发布局。
    const selection = getSelection();
    const anchor = selection?.anchorNode, focus = selection?.focusNode;
    const scoreFormat = network ? new Intl.NumberFormat(locale, { maximumFractionDigits: 4 }) : null;
    // 表头占共用网格的第一个子元素，候选行从第二个开始。
    entries.forEach((entry, index) => {
        const row = candidateRows.children[index + 1] ?? candidateRows.appendChild(document.createElement("button"));
        const key = candidateKey(entry), pressed = String(entry === selected);
        if (row.type !== "button") row.type = "button";
        if (row.dataset.moveKey !== key) row.dataset.moveKey = key;
        if (row.getAttribute("aria-pressed") !== pressed) row.setAttribute("aria-pressed", pressed);
        const label = candidateMoveLabel(entry, state);
        let score, depth;
        if (entry.move) {
            if (network) score = entry.score === null ? "—" : scoreFormat.format(entry.score);
            else score = incomplete(entry) ? tr("thrpMoveIncomplete") : formatWeightedScore(entry.score);
        } else {
            if (!safe) depth = engine === SearchEngine.Anytime ? tr("moveDepth", entry.depth) : tr(detailLabels[engine][0]);
            score = entry.value === null ? "—" : formatPercent(entry.value);
        }
        const fields = depth ? [score, label, depth] : [score, label];
        fields.forEach((text, column) => {
            const part = row.children[column] ?? row.appendChild(document.createElement("span"));
            if (part.firstChild === anchor || part.firstChild === focus) updateText(part, text);
            else if (part.textContent !== text) part.textContent = text;
        });
        while (row.childElementCount > fields.length) row.lastElementChild.remove();
    });
    while (candidateRows.children.length > entries.length + 1) candidateRows.lastElementChild.remove();
}

candidateRows.addEventListener("pointerover", event => {
    hoverCandidate(event.target.closest("button[data-move-key]")?.dataset.moveKey ?? null);
});
candidateRows.addEventListener("pointerleave", () => hoverCandidate(null));
candidateRows.addEventListener("click", event => {
    const row = event.target.closest("button[data-move-key]");
    const selection = getSelection();
    if (!row || (event.detail && !selection.isCollapsed && selection.getRangeAt(0).intersectsNode(row))) return;
    selectedCell = -1;
    candidateSelection.chosen = row.dataset.moveKey;
    render();
    updateDetailSelection();
});
