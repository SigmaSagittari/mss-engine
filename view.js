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

function formatCount(value) {
    const scientific = typeof value === "string" && value.includes("e") ? value : Number(value).toExponential(6);
    const [mantissa, exponentText] = scientific.split("e");
    const exponent = Number(exponentText);
    if (exponent >= 15)
        return scientific;
    const unit = Math.max(0, Math.floor(exponent / 3));
    const digits = (Number(mantissa) * 10 ** (exponent - unit * 3)).toPrecision(7);
    return (unit <= 1 ? Number(digits).toString() : digits) + ["", "K", "M", "B", "T"][unit];
}

function formatPercent(value) {
    const percent = Number(value) * 100;
    return `${percent > 0 && percent < 0.0001 ? percent.toExponential(3) : percent.toFixed(4)}%`;
}

function formatWeightedScore(score, compact = false) {
    if (!Number.isFinite(score) || score <= 0) return "—";
    const value = Math.log2(score);
    return compact ? value.toFixed(1) : numberText(value, { maximumSignificantDigits: 8, signDisplay: "exceptZero" });
}

function renderAnalysisResult() {
    const result = search.result;
    const running = search.controller && result && !result.paused && !result.finished && !result.limitReached;
    let status = "";
    if (result?.finished) status = result.engine === SearchEngine.BruteForce ? "exactComplete" : "searchComplete";
    else if (result?.limitReached) status = "nodeLimitReached";
    else if (result?.paused) status = "searchPaused";
    else if (search.controller) status = result ? "searching" : "startingSearch";
    const sample = search.samples[0];
    const speed = running ? (result.nodes - sample.count) * 1000 / Math.max(1, performance.now() - sample.time) : 0;
    analysisSummary.hidden = !status;
    updateText(searchStatus, status ? tr(status) : "");
    updateText(searchCount, result?.nodes > 0 ? tr("nodeCount", formatCount(result.nodes)) : "");
    updateText(searchSpeed, speed > 0 ? tr("nodeSpeed", formatCount(Math.round(speed))) : "");
    updateText(searchDepth, result?.completedDepth > 0 ? tr("completedDepth", result.completedDepth) : "");
    const hasThrPDetails = !thrpResultPanel.hidden && !thrpResultDetails.hidden;
    const count = hasThrPDetails ? thrpResult.candidateCount : candidateCount;
    boardCountRow.hidden = !count && !probabilityPending;
    updateText(boardCount, count ? (hasThrPDetails ? Number(count).toLocaleString(locale) : formatCount(count)) : "");
}

function cellCoordinate(cell, state) {
    const row = letterLabel(Math.floor(cell / state.cols));
    const col = cell % state.cols + 1;
    return row + col;
}

function cellPosition(cell, state) {
    return tr("cellPosition", cellCoordinate(cell, state));
}

function renderTableRows(table, rows, columns, renderRow) {
    const body = table.tBodies[0];
    rows.forEach((value, index) => {
        const row = body.rows[index] ?? body.insertRow();
        while (row.cells.length < columns) row.insertCell();
        renderRow(row, value, index);
    });
    while (body.rows.length > rows.length) body.deleteRow(rows.length);
}

function renderObserve(observeResult, heading, observation, branches) {
    observeResult.hidden = !observation;
    if (!observation) return;
    const hasScores = branches.length > 0;
    heading.hidden = !hasScores;
    const digits = [...observation.keys()].filter(digit => Number(observation[digit]) !== 0);
    renderTableRows(observeResult, digits, 3, (row, digit) => {
        updateText(row.cells[0], digit === 9 ? tr("mineHit") : tr("numberOutcome", digit));
        updateText(row.cells[1], formatPercent(observation[digit]));
        row.cells[2].hidden = !hasScores;
        if (hasScores) {
            const branch = branches.find((item) => item.digit === digit);
            updateText(row.cells[2], digit === 9 ? "0%" : branch ? formatPercent(branch.value) : "—");
        }
    });
}

const detailLabels = {
    [SearchEngine.Safe]: ["guaranteedSafe", "safeChance"],
    [SearchEngine.Anytime]: ["anytime", "currentScore"],
    [SearchEngine.BruteForce]: ["exactEnumeration", "exactWinRate"]
};

function renderDetail() {
    const cell = cellDetail.cell;
    cellDetail.panel.hidden = cell < 0;
    if (cellDetail.panel.hidden) return;
    const state = activeState();
    const candidate = !thrpResult && search.result ? selectedCandidate() : null;
    const move = candidate?.cell === cell ? candidate : null;
    const { data: detailData, parts } = cellDetail;
    const { position: detailPosition, status: detailStatus, content: detailContent, risk: detailRisk,
        engine: detailEngine, "score-row": detailScoreRow, "score-label": detailScoreLabel, score: detailScore,
        columns: detailColumns, side: detailSide, "observe-result": observeResult,
        "observe-score-heading": observeHeading, "anytime-search-history": searchHistory } = parts;
    updateText(detailPosition, cellPosition(cell, state));
    detailStatus.hidden = !detailStatus.textContent;
    detailContent.hidden = !detailData;
    if (detailData) updateText(detailRisk, formatPercent(detailData.probability));
    const risk = detailData?.longTermRisk;
    parts["long-term-risk"].hidden = !risk;
    if (risk) {
        const bodyProbability = parts["risk-body-union"];
        updateText(bodyProbability, formatPercent(risk.bodyUnion));
        bodyProbability.parentElement.hidden = Number(risk.bodyUnion) === 0;
        const distribution = parts["risk-restriction-distribution"];
        const counts = risk.restrictionCounts;
        let index = 0;
        for (let k = 0; k < counts.length; ++k) {
            if (Number(counts[k]) === 0) continue;
            const row = distribution.children[index++] ?? distribution.appendChild(document.createElement("div"));
            updateText(row, tr("restrictionsHit", k, formatPercent(counts[k])));
        }
        while (distribution.childElementCount > index) distribution.lastElementChild.remove();
        distribution.previousElementSibling.hidden = distribution.childElementCount === 0;
    }
    const engine = search.result?.engine;
    detailScoreRow.hidden = !move;
    updateText(detailEngine, move ? tr(detailLabels[engine][0]) : "");
    if (move) {
        updateText(detailScoreLabel, tr(detailLabels[engine][1]));
        const score = move.value;
        updateText(detailScore, score === null ? "—" : formatPercent(score));
    }
    const anytimeMove = engine === SearchEngine.Anytime ? move : undefined;
    renderObserve(observeResult, observeHeading, detailData?.observe, anytimeMove?.branches ?? []);
    const history = anytimeMove?.history ?? [];
    searchHistory.hidden = detailSide.hidden = history.length === 0;
    detailColumns.classList.toggle("split", !detailSide.hidden);
    renderTableRows(searchHistory, history, 2, (row, { depth, value }, index) => {
        updateText(row.cells[0], String(depth));
        updateText(row.cells[1], formatPercent(value));
        row.classList.toggle("latest", index === history.length - 1);
    });
}

const thrpDetailsButton = document.getElementById("thrp-calculate-details");
const thrpResultDetails = document.getElementById("thrp-result-details");

const thrpBars = document.querySelector("#thrp-distribution ul");

function fitThrPLabels() {
    const count = thrpBars.children.length;
    const width = thrpBars.clientWidth;
    if (!count || !width) return;
    const maxLabels = Math.max(2, Math.floor(width / 64));
    const dense = count > maxLabels;
    thrpBars.classList.toggle("thrp-dense", dense);
    const labels = new Set();
    if (dense)
        for (let i = 0; i < maxLabels; ++i)
            labels.add(Math.round(i * (count - 1) / (maxLabels - 1)));
    let previousRight = -Infinity;
    for (let i = 0; i < count; ++i) {
        const label = thrpBars.children[i].lastElementChild;
        label.hidden = dense && !labels.has(i);
        if (label.hidden) continue;
        const { left, right } = label.getBoundingClientRect();
        if (left < previousRight + 4) label.hidden = true;
        else previousRight = right;
    }
}

window.addEventListener("resize", fitThrPLabels);

function renderThrPResult() {
    const result = thrpResult;
    if (!result || result.engine === ThrPEngine.JavaSafeEff || result.engine === ThrPEngine.NN) {
        thrpResultPanel.hidden = true;
        return;
    }
    if (result.status === ThrPStatus.ProofOnly || result.status === ThrPStatus.TooManyLayouts) {
        thrpResultDetails.hidden = true;
        thrpDetailsButton.hidden = false;
        thrpResultPanel.hidden = false;
        return;
    }
    const entry = selectedCandidate();
    const { completedLayouts, wins } = entry ?? result;
    const buckets = (entry?.distribution ?? result.winningThrP).slice();
    if (!Number.isInteger(completedLayouts) || buckets.some(bucket => bucket.length !== 5 || !Array.isArray(bucket[2]))) {
        clearThrPResult();
        throw new UiError("outdatedWasm");
    }
    const formatRate = count => {
        const percent = (count / result.candidateCount).toLocaleString(locale, { style: "percent", maximumFractionDigits: 2 });
        return `${count.toLocaleString(locale)}(${percent})`;
    };
    updateText(document.getElementById("thrp-wins"), `${formatRate(wins)}\u00a0/\u00a0${formatRate(result.rootEligible)}`);
    const completed = document.getElementById("thrp-completed-layouts");
    const allLayoutsSearched = completedLayouts === result.rootEligible;
    updateText(completed, `${numberText(completedLayouts)}\u00a0/\u00a0${numberText(result.rootEligible)}`);
    completed.parentElement.hidden = allLayoutsSearched;
    document.getElementById("thrp-unsearched-legend").hidden = allLayoutsSearched;
    const figure = document.getElementById("thrp-distribution");
    setLocalizedText(figure.querySelector("figcaption"), result.minThrPPercent ? "thrpDistribution" : "thrpAllDistribution", result.minThrPPercent);
    const discardedLabel = result.minThrPPercent ? "thrpDiscarded" : "thrpLost";
    setLocalizedText(document.querySelector(".thrp-discarded[data-i18n]"), discardedLabel);
    const maxExtra = Math.max(0, ...buckets.map(([, , wins]) => wins.length - 1));
    document.getElementById("thrp-extra-legend").hidden = maxExtra === 0;
    if (buckets.length) {
        const clickColors = Array.from({ length: maxExtra + 1 }, (_, extra) =>
            `color-mix(in hsl, var(--thrp-won-color), var(--thrp-extra-color) ${100 * extra / Math.max(1, maxExtra)}%)`);
        const chips = clickColors.slice(1).map((color, index) => {
            const chip = document.createElement("span");
            chip.className = "thrp-extra-chip";
            chip.style.setProperty("--thrp-color", color);
            chip.textContent = numberText(index + 1);
            return chip;
        });
        document.getElementById("thrp-extra-colors").replaceChildren(...chips);
        buckets.sort(([a, b], [c, d]) => a / b - c / d);
        const totals = buckets.map(([, , wins, discarded, unsearched]) => wins.reduce((sum, count) => sum + count, discarded + unsearched));
        const maxCount = Math.max(...totals);
        const axisMax = 10 ** Math.ceil(Math.log10(maxCount));
        const height = count => 100 * Math.log1p(count) / Math.log1p(axisMax);
        const axis = figure.querySelector(".thrp-y-axis");
        const ticks = document.createDocumentFragment();
        const maxLabel = axisMax.toLocaleString(locale);
        axis.style.minWidth = `${maxLabel.length + 1}ch`;
        for (let count = 0; count <= axisMax; count = count ? count * 10 : 1) {
            const tick = document.createElement("span");
            tick.textContent = count.toLocaleString(locale);
            tick.style.top = `${100 - height(count)}%`;
            ticks.append(tick);
        }
        axis.replaceChildren(ticks);

        const rows = document.createDocumentFragment();
        for (const [index, [numerator, denominator, wins, discarded, unsearched]] of buckets.entries()) {
            const label = document.createElement("span");
            label.textContent = (numerator / denominator).toLocaleString(locale, { style: "percent", maximumFractionDigits: 2 });
            const track = document.createElement("div");
            track.className = "thrp-bar-track";
            const total = totals[index];
            const totalHeight = height(total);
            track.style.setProperty("--thrp-bar-height", `${totalHeight}%`);
            const stack = document.createElement("div");
            stack.className = "thrp-bar-stack";
            const segments = [
                ...wins.map((count, extra) => [count, extra ? tr("thrpExtraClicks", extra) : tr("thrpFeasible"), clickColors[extra]]),
                [discarded, tr(discardedLabel), "var(--thrp-discarded-color)"],
                [unsearched, tr("thrpUnsearched"), "var(--thrp-unsearched-color)"]
            ];
            const details = [];
            for (const [count, description, color] of segments) {
                if (!count) continue;
                const bar = document.createElement("span");
                bar.className = "thrp-bar";
                bar.style.setProperty("--thrp-color", color);
                bar.style.flexGrow = count;
                details.push(`${description} · ${numberText(count)}`);
                stack.append(bar);
            }
            const value = document.createElement("span");
            value.className = "thrp-bar-value";
            value.textContent = total.toLocaleString(locale);
            track.append(stack, value);
            const row = document.createElement("li");
            row.title = [tr("thrpBar", label.textContent, value.textContent), ...details].join("\n");
            row.setAttribute("aria-label", row.title);
            row.append(track, label);
            rows.append(row);
        }
        thrpBars.replaceChildren(rows);
    }
    figure.hidden = !buckets.length;
    thrpDetailsButton.hidden = true;
    thrpResultDetails.hidden = false;
    thrpResultPanel.hidden = false;
    renderAnalysisResult();
    if (buckets.length) fitThrPLabels();
}

const pressedCells = new Set();

const candidateList = document.getElementById("candidate-list");
const candidateRows = document.getElementById("candidate-rows");
const thrpOpenMoves = new Map();
let allCandidates = [];
let visibleCandidates = [];
let candidateFilterCell = -1;
let hardCandidateKey = null;
let hoverCandidateKey = null;
let boardPreview = null;

function candidateKey(entry) {
    if (!entry.move) return `w/${entry.cell}`;
    const { kind, cell, addFlags, removeFlags } = entry.move;
    return `${kind}/${cell}/${addFlags.join(",")}/${removeFlags.join(",")}`;
}

function selectedCandidate() {
    const picked = hardCandidateKey && visibleCandidates.find(entry => candidateKey(entry) === hardCandidateKey);
    if (picked) return picked;
    if (mode !== "reviewer") return visibleCandidates[0];
    const frame = reviewer.frame;
    if (!frame.move) return null;
    const key = candidateKey(frame);
    return visibleCandidates.find(entry => candidateKey(entry) === key) ?? frame;
}

function resetCandidateSelection() {
    hardCandidateKey = null;
    hoverCandidateKey = null;
    candidateFilterCell = -1;
}

function clearCandidateFilter() {
    clearBoardSelection();
    resetCandidateSelection();
}

function filterCandidatesAt(cell) {
    if (!activeState().candidates?.has(cell) || !allCandidates.some(entry => (entry.move ?? entry).cell === cell))
        return;
    resetCandidateSelection();
    candidateFilterCell = cell;
}

function refreshCandidatePreview() {
    const previous = boardPreview;
    const entry = visibleCandidates.find(item => candidateKey(item) === hoverCandidateKey) ?? selectedCandidate();
    boardPreview = entry?.move ?? entry;
    if (previous === boardPreview) return;
    const state = activeState();
    const affected = new Set();
    for (const move of [previous, boardPreview])
        if (move) for (const cell of [move.cell, ...(move.addFlags ?? []), ...(move.removeFlags ?? [])]) affected.add(cell);
    for (const cell of affected)
        if (boardElement.children[cell] && cell < state.cells.length) updateCell(boardElement.children[cell], cell, state);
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

function renderCandidateList() {
    const state = activeState();
    const engine = search.result?.engine;
    const safe = !thrpResult && engine === SearchEngine.Safe;
    const recommended = search.result?.recommended;
    const reviewing = mode === "reviewer";
    allCandidates = reviewing ? state.moves ?? [] : thrpResult?.moves ?? [...search.moves.values()].sort((a, b) =>
        a.value === b.value ? (b.cell === recommended) - (a.cell === recommended) : (b.value ?? -Infinity) - (a.value ?? -Infinity));
    const matching = candidateFilterCell < 0 ? allCandidates : allCandidates.filter(entry => (entry.move ?? entry).cell === candidateFilterCell);
    if (!matching.length && candidateFilterCell >= 0) clearCandidateFilter();
    visibleCandidates = candidateFilterCell < 0 ? allCandidates : matching;
    candidateList.hidden = !visibleCandidates.length;
    candidateRows.classList.toggle("winrate", !reviewing && !thrpResult && !safe);
    const selected = selectedCandidate();
    const network = reviewing || thrpResult?.engine === ThrPEngine.NN;
    setLocalizedText(candidateRows.firstElementChild.firstElementChild, network ? "networkScore" : "score");
    const incomplete = entry => !network && thrpResult.status === ThrPStatus.QueryLimit && entry.completedLayouts < thrpResult.rootEligible;
    thrpOpenMoves.clear();
    for (const entry of allCandidates)
        if (entry.move?.kind === ThrPAction.Open && entry.score !== null && !incomplete(entry)) thrpOpenMoves.set(entry.move.cell, entry);
    // 复盘切手时整表一起变化。只在写入前读一次选区，避免逐格读写交替触发布局。
    const selection = reviewing ? getSelection() : null;
    const anchor = selection?.anchorNode, focus = selection?.focusNode;
    const scoreFormat = reviewing ? new Intl.NumberFormat(locale, { maximumFractionDigits: 4 }) : null;
    // 表头占共用网格的第一个子元素，候选行从第二个开始。
    visibleCandidates.forEach((entry, index) => {
        const row = candidateRows.children[index + 1] ?? candidateRows.appendChild(document.createElement("button"));
        row.type = "button";
        row.dataset.moveKey = candidateKey(entry);
        row.setAttribute("aria-pressed", String(entry === selected));
        const label = candidateMoveLabel(entry, state);
        let score, depth;
        if (entry.move) {
            if (network) score = entry.score === null ? "—" : scoreFormat ? scoreFormat.format(entry.score) : numberText(entry.score, { maximumFractionDigits: 4 });
            else score = incomplete(entry) ? tr("thrpMoveIncomplete") : formatWeightedScore(entry.score);
        } else {
            if (!safe) depth = engine === SearchEngine.Anytime ? tr("moveDepth", entry.depth) : tr(detailLabels[engine][0]);
            score = entry.value === null ? "—" : formatPercent(entry.value);
        }
        const fields = depth ? [score, label, depth] : [score, label];
        fields.forEach((text, column) => {
            const part = row.children[column] ?? row.appendChild(document.createElement("span"));
            if (!reviewing || part.firstChild === anchor || part.firstChild === focus) updateText(part, text);
            else if (part.textContent !== text) part.textContent = text;
        });
        while (row.childElementCount > fields.length) row.lastElementChild.remove();
    });
    while (candidateRows.children.length > visibleCandidates.length + 1) candidateRows.lastElementChild.remove();
    refreshCandidatePreview();
}

candidateRows.addEventListener("pointerover", event => {
    hoverCandidateKey = event.target.closest("button[data-move-key]")?.dataset.moveKey ?? null;
    refreshCandidatePreview();
});
candidateRows.addEventListener("pointerleave", () => {
    hoverCandidateKey = null;
    refreshCandidatePreview();
});
candidateRows.addEventListener("click", event => {
    const row = event.target.closest("button[data-move-key]");
    const selection = getSelection();
    if (!row || (event.detail && !selection.isCollapsed && selection.getRangeAt(0).intersectsNode(row))) return;
    clearBoardSelection();
    hardCandidateKey = row.dataset.moveKey;
    render();
    updateDetailSelection();
});

function clearPressedCells() {
    for (const cell of pressedCells)
        boardElement.children[cell].classList.remove("open");
    pressedCells.clear();
}

function updatePressedCells() {
    clearPressedCells();
    if (mode !== "play" || operationBusy || playState.lost || playState.won)
        return;
    for (const { cell } of boardPresses.values()) {
        const value = playState.cells[cell];
        const targets = value >= "1" && value <= "8" ? neighbors(cell, playState) : [cell];
        for (const target of targets) {
            if (playState.cells[target] !== "?" || playState.playerFlags.has(target))
                continue;
            boardElement.children[target].classList.add("open");
            pressedCells.add(target);
        }
    }
}

function updateCell(button, cell, state) {
    const reviewing = mode === "reviewer";
    const thrpMove = reviewing || thrpResult ? boardPreview : null;
    const value = state.cells[cell];
    const isHidden = value === "?";
    const searchMove = search.moves.get(cell);
    const thrpOpen = thrpOpenMoves.get(cell);
    const showSearch = (isHidden || value === "S") && searchMove;
    const highlighted = boardPreview?.cell === cell;
    const thrpTarget = highlighted && thrpMove;
    const playerFlag = (mode !== "play" || isHidden) && state.playerFlags.has(cell);
    const thrpFlag = !playerFlag && thrpMove?.kind === ThrPAction.Chord && thrpMove.addFlags.includes(cell);
    const thrpUnflag = thrpMove?.kind === ThrPAction.Chord && thrpMove.removeFlags.includes(cell);
    // 先算出最终样式和文字；概率刷新时只写变化项，不清空再恢复整格。
    let className = "cell";
    let label = cellPosition(cell, state);
    let text = "";
    let detail = "";
    if (state.candidates?.has(cell)) {
        className += " analysis-goal";
        label = tr("cellDescription", label, tr("candidate"));
    }
    button.removeAttribute("title");
    if ((value >= "0" && value <= "8") || pressedCells.has(cell))
        className += " open";
    if (value >= "1" && value <= "8")
        className += ` number-${value}`;
    if (value === "S")
        className += " forced-safe";
    else if (value === "M")
        className += " forced-mine";
    if (thrpFlag)
        className += " thrp-flag";
    if (thrpUnflag)
        className += " thrp-unflag";
    if (playerFlag) {
        className += " flagged";
        text = "⚑";
    } else if (value === "*") {
        className += " mine";
        if (cell === state.lostCell)
            className += " hit-mine";
        text = "✹";
    } else if (showSearch) {
        className += " analysis-candidate";
        const score = searchMove.value;
        detail = search.result.engine === SearchEngine.BruteForce ? tr("exact") : tr("moveDepth", searchMove.depth);
        button.title = tr("moveScore", (Number(score) * 100).toFixed(4), detail);
        text = score === null ? "—" : `${(Number(score) * 100).toFixed(1)}%`;
        label = tr("cellDescription", label, button.title);
    } else if ((isHidden || value === "S") && thrpOpen) {
        className += " analysis-candidate";
        const network = reviewing || thrpResult.engine === ThrPEngine.NN;
        text = network ? thrpOpen.score.toFixed(1) : formatWeightedScore(thrpOpen.score, true);
        if (!network && thrpOpen.completedLayouts === thrpResult.rootEligible) detail = tr("exact");
    } else if (isHidden && probabilityDisplay.checked && probabilities?.[cell] !== undefined) {
        className += " probability-cell";
        const probability = probabilities[cell];
        if (probability === 0)
            className += " prob-safe";
        else if (probability === 1)
            className += " prob-mine";
        text = (probability * 100).toFixed(1).replace(/^100\.0$/, "100");
    } else if (!isHidden) {
        text = value === "0" ? "" : value;
    }
    if (mode === "analysis" && selectedCell === cell)
        className += " selected";
    if (mode === "analysis" && hoveredCell === cell)
        className += " hovered";
    if (highlighted)
        className += " analysis-best";
    if (mode === "play" && state.firstMove && isHidden && state.effOpening?.has(cell)) {
        className += " eff-opening";
        label = tr("cellDescription", label, tr("recommendedOpening"));
    }
    if (thrpTarget) {
        const action = { [ThrPAction.Open]: "thrpOpen", [ThrPAction.Chord]: "thrpChord", [ThrPAction.Unflag]: "thrpUnflag" }[thrpMove.kind];
        label = tr("cellDescription", label, tr(action));
    } else if (thrpFlag || thrpUnflag)
        label = tr("cellDescription", label, tr(thrpFlag ? "thrpFlag" : "thrpUnflag"));
    if (detail && button.dataset.analysisDetail !== detail) button.dataset.analysisDetail = detail;
    else if (!detail) button.removeAttribute("data-analysis-detail");
    if (button.getAttribute("aria-label") !== label)
        button.setAttribute("aria-label", label);
    if (button.className !== className)
        button.className = className;
    if (button.textContent !== text)
        button.textContent = text;
    button.tabIndex = mode === "play" || cell === Math.max(0, selectedCell) ? 0 : -1;
}

function makeCell(cell, state) {
    const button = document.createElement("button");
    button.type = "button";
    button.dataset.cell = cell;
    button.setAttribute("role", "gridcell");
    updateCell(button, cell, state);
    return button;
}

const playStats = document.getElementById("play-stats");
const playTime = document.getElementById("play-time");
const playClicks = document.getElementById("play-clicks");
let playTimeTimer;

function renderPlayTime() {
    clearTimeout(playTimeTimer);
    if (playStats.hidden) return;
    const { startedAt, finishedAt } = playState;
    const elapsed = startedAt === null ? 0 : (finishedAt ?? performance.now()) - startedAt;
    updateText(playTime, numberText(elapsed / 1000, { style: "unit", unit: "second", minimumFractionDigits: 3, maximumFractionDigits: 3 }));
    if (startedAt !== null && finishedAt === undefined)
        playTimeTimer = setTimeout(renderPlayTime, 100);
}

const boardRowLabels = document.getElementById("board-row-labels");
const boardColumnLabels = document.getElementById("board-column-labels");
const rowLetters = "ABEFGHJKMNPTVWXY";

function letterLabel(index) {
    let label = "";
    for (let number = index + 1; number > 0; number = Math.floor((number - 1) / rowLetters.length))
        label = rowLetters[(number - 1) % rowLetters.length] + label;
    return label;
}

function renderBoardLabels(axis, count, label) {
    axis.hidden = !coordinateDisplay.checked;
    if (axis.hidden || axis.childElementCount === count) return;
    axis.replaceChildren(...Array.from({ length: count }, (_, index) => {
        const item = document.createElement("span");
        item.textContent = label(index);
        return item;
    }));
}

function render() {
    const state = activeState();
    if (!state)
        return;
    renderCandidateList();
    clearPressedCells();
    renderBoardLabels(boardRowLabels, state.rows, letterLabel);
    renderBoardLabels(boardColumnLabels, state.cols, index => index + 1);
    boardElement.style.gridTemplateColumns = `repeat(${state.cols}, var(--cell-size, 34px))`;
    const boardWidth = boardElement.closest(".game-area").clientWidth - 60 - boardRowLabels.offsetWidth;
    const cellSize = cellSizeSetting.value === "auto" ? Math.max(25, Math.min(38, Math.floor(boardWidth / state.cols))) : Number(cellSizeSetting.value);
    boardElement.parentElement.style.setProperty("--cell-size", `${cellSize}px`);
    if (boardElement.children.length !== state.cells.length) {
        boardElement.replaceChildren();
        for (let cell = 0; cell < state.cells.length; ++cell)
            boardElement.append(makeCell(cell, state));
    } else
        for (let cell = 0; cell < state.cells.length; ++cell)
            updateCell(boardElement.children[cell], cell, state);
    const playing = mode === "play";
    const finished = playing && (state.lost || state.won);
    document.getElementById("review-open").hidden = !finished || !state.reviewSteps?.length;
    document.getElementById("review-mode").disabled = operationBusy;
    playStats.hidden = !playing || finished;
    if (!playStats.hidden) updateText(playClicks, numberText(state.clicks));
    renderPlayTime();
    if (operationBusy || finished)
        boardPresses.clear();
    updatePressedCells();
    document.getElementById("play-mode").checked = playing;
    document.getElementById("analysis-mode").checked = mode === "analysis";
    for (const id of ["play-mode", "analysis-mode", "open-settings", "new-game", "board-data"])
        document.getElementById(id).disabled = operationBusy;
    const reviewing = mode === "reviewer";
    boardElement.inert = operationBusy || reviewing;
    document.getElementById("new-game").hidden = !playing;
    const autoPlay = document.getElementById("play-until-no-safe");
    autoPlay.hidden = !playing;
    autoPlay.disabled = operationBusy || finished;
    analysisGoal.disabled = operationBusy || finished;
    thrpDetailsButton.disabled = operationBusy || finished;
    document.getElementById("board-status").textContent = tr(reviewing ? "reviewer" : playing ? state.lost ? "gameOver" : state.won ? "victory" : "playBoard" : "analysisDraft");
    const boardMeta = document.getElementById("board-meta");
    boardMeta.hidden = playing;
    if (!playing) boardMeta.textContent = reviewing ? reviewer.seed : tr("boardDimensions", state.cols, state.rows, state.mines);
    const remaining = state.mines - state.playerFlags.size;
    document.getElementById("mine-counter").textContent = playing ? tr("boardDimensions", state.cols, state.rows, remaining) : tr("remainingMines", remaining);
    cellEditor.hidden = mode !== "analysis";
    if (mode === "analysis") {
        cellEditor.disabled = operationBusy;
        for (const key of cellEditor.querySelectorAll("[data-value]"))
            key.setAttribute("aria-pressed", String(key.dataset.value === analysisBrush));
    }
    renderThrPResult();
    search.render();
}
