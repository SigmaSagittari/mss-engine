// 普通分析串行引用同一个计算 ID；候选标记 G 不改变观测约束。
function calculate(state, options, isCurrent) {
    const config = { algo: shapeAlgo.value };
    if (options.risk) Object.assign(config, templateRiskSettings());
    const snapshot = { ...boardSnapshot(state), algo: config.algo };
    const key = JSON.stringify(snapshot);
    const includeProbabilities = options.includeProbabilities ?? true;
    const task = async () => {
        if (!isCurrent()) return;
        const cached = cachedAnalysis && cachedAnalysis.key === key ? cachedAnalysis : null;
        if (cached && options.cell === undefined && (!includeProbabilities || cached.data.probabilities))
            return cached.data;
        const input = cached ? { analysisId: cached.data.analysisId } : snapshot;
        const result = await requestApi("/api/analyze", { ...input, ...config, ...options, includeProbabilities });
        cachedAnalysis = { key, data: { ...cached?.data, ...result } };
        return options.cell === undefined ? cachedAnalysis.data : result;
    };
    analysisRequestQueue = analysisRequestQueue.then(task, task);
    return analysisRequestQueue;
}

function templateRiskSettings() {
    const prefix = Number(templatePrefix.value);
    const eventLimit = Number(ltrEventLimit.value);
    if (!Number.isInteger(prefix) || prefix < 1 || prefix > Number(templatePrefix.max)) throw new UiError(ApiError.TemplatePrefix);
    if (!Number.isInteger(eventLimit) || eventLimit < 1 || eventLimit > 2147483647) throw new UiError(ApiError.LtrEventLimit);
    return { templatePrefix: prefix, ltrEventLimit: eventLimit };
}

function setDetail(data, message = "", ...args) {
    cellDetail.data = data;
    setLocalizedText(cellDetail.parts.status, message, ...args);
    renderDetail();
}

function resetCellDetail() {
    ++cellDetail.revision;
    cellDetail.cell = -1;
    cellDetail.data = null;
    setLocalizedText(cellDetail.parts.status);
}

function updateDetailSelection() {
    const candidate = !thrpResult && search.result ? candidateView.selected : null;
    const cell = mode === "analysis" && selectedCell >= 0 ? selectedCell : candidate?.cell ?? -1;
    if (cell === cellDetail.cell) return;
    if (cell >= 0) requestDetail(cell);
    else {
        resetCellDetail();
        renderDetail();
    }
}

async function requestDetail(cell) {
    const request = ++cellDetail.revision;
    const state = activeState();
    const isCurrent = () => request === cellDetail.revision && activeState() === state;
    const changed = cellDetail.cell !== cell;
    cellDetail.cell = cell;
    const revealed = state.cells[cell] >= "0" && state.cells[cell] <= "8";
    if (revealed) {
        setDetail({ probability: 0, observe: null });
        return;
    }
    if (changed || !cellDetail.data) setDetail(null, "reading");
    try {
        const data = await calculate(state, { cell, includeProbabilities: false, risk: true }, isCurrent);
        if (isCurrent()) {
            candidateCount = data.candidateCount;
            setDetail(data);
            renderLayoutCount();
        }
    } catch (error) {
        if (isCurrent()) {
            const message = localizedError(error);
            setDetail(null, message.key, ...message.args);
        }
    }
}

function openAnalysis(board, message = "") {
    const source = activeState() ?? playState;
    analysisState = board ?? { ...boardSnapshot(source), clicks: source.clicks, playerFlags: new Set(source.playerFlags), candidates: new Set() };
    analysisBrush = null;
    openBoard("analysis");
    setMessage(boardMessage, message, message ? "success" : "");
}

function scheduleProbabilityUpdate(keepPrevious = false) {
    if (!keepPrevious) selectedCell = -1;
    search.clear();
    updateProbabilities(keepPrevious);
}

function updateProbabilities(keepPrevious = false) {
    const revision = ++probabilityRevision;
    const state = activeState();
    const finished = mode === "play" && (state.lost || state.won);
    probabilityPending = probabilityDisplay.checked && !finished;
    if (!keepPrevious || !probabilityPending) probabilities = null;
    if (!probabilityPending) {
        candidateCount = "";
        return;
    }
    const isCurrent = () => revision === probabilityRevision;
    probabilityUpdateQueue = probabilityUpdateQueue.then(async () => {
        if (!isCurrent())
            return;
        try {
            const result = await calculate(state, {}, isCurrent);
            if (!isCurrent())
                return;
            // 编辑器可以清除个别格的显示值，计算缓存仍保留完整结果。
            probabilities = result.probabilities.slice();
            candidateCount = result.candidateCount;
            probabilityPending = false;
            renderProbabilities();
        } catch (error) {
            if (!isCurrent())
                return;
            probabilities = null;
            probabilityPending = false;
            candidateCount = "";
            renderProbabilities();
            setErrorMessage(boardMessage, error);
        }
    });
}

function editAnalysisCells(targets, value, firstStrokeEdit = false) {
    const { cells, candidates, playerFlags } = analysisState;
    const marking = value === "G";
    const changed = marking ? [...targets] : [...targets].filter(cell => cells[cell] !== value);
    if (!changed.length) return changed;
    if (marking) {
        for (const cell of changed)
            if (!candidates.delete(cell)) candidates.add(cell);
    } else {
        const next = cells.split("");
        const revealed = /[0-8]/.test(value);
        let clicks = analysisState.clicks;
        for (const cell of changed) {
            if (revealed || /[0-8]/.test(cells[cell])) clicks = null;
            if (revealed) playerFlags.delete(cell);
            if (value === "?" && probabilities) probabilities[cell] = undefined;
            next[cell] = value;
        }
        analysisState = { ...analysisState, cells: next.join(""), clicks };
        ++probabilityRevision;
        if (firstStrokeEdit) ++cellDetail.revision;
    }
    if (firstStrokeEdit) {
        clearThrPResult();
        search.clear();
    }
    return changed;
}

function finishAnalysisEdit(previous, candidatesChanged = false) {
    const boardChanged = previous !== analysisState.cells;
    if (!boardChanged && !candidatesChanged) return;
    clearThrPResult();
    if (boardChanged) {
        scheduleProbabilityUpdate(true);
        if (selectedCell >= 0) requestDetail(selectedCell);
    } else search.clear();
    render();
    setMessage(boardMessage, "editedBoard", "success");
}

let thrpResult = null;
let thrpDetailsRequest = null;

function clearThrPResult() {
    thrpResult = null;
    thrpDetailsRequest = null;
    thrpResultPanel.hidden = true;
    resetCandidateSelection();
    setMessage(analysisMessage, "");
}

function showThrPProgress(progress) {
    const key = { [ThrPPhase.Enumeration]: "thrpEnumerating", [ThrPPhase.Filtering]: !progress.minThrPPercent ? "thrpEnumerating" : progress.rootAnalyzed ? "thrpRoot" : "thrpRootNodes",
        [ThrPPhase.Search]: progress.minThrPPercent ? "thrpSearching" : "thrpCusSearching" }[progress.phase];
    if (key === undefined) throw new UiError("outdatedWasm");
    setMessage(analysisMessage, key, "", progress);
}

function thrpSnapshot(state, clicks = state.clicks) {
    const playerFlags = Array.from(state.cells, (_, cell) => state.playerFlags.has(cell) ? "1" : "0").join("");
    const snapshot = { ...analysisSnapshot(state), playerFlags };
    if (clicks !== null) snapshot.clicks = clicks;
    return snapshot;
}

function thrpSettings(strategy, stopAfterProof, valueProperty) {
    const settings = { strategy, stopAfterProof, scoreTable: byId("thrp-score-table").value };
    for (const input of document.querySelectorAll('#settings-thrp input[type="number"][name]'))
        settings[input.name] = input[valueProperty];
    return settings;
}

async function requestThrPAnalysis(fields, details = false) {
    if (!fields || operationBusy || (mode === "play" && (playState.lost || playState.won))) return;
    const settings = thrpSettings(thrpStrategy.value, !details, "valueAsNumber");
    const controller = new AbortController();
    operationBusy = true;
    search.clear();
    setMessage(analysisMessage, "countingLayouts");
    render();
    const stopButtonTimer = setTimeout(() => {
        thrpController = controller;
        render();
    }, 160);
    let useWinrate = false;
    try {
        await search.stopQueue;
        controller.signal.throwIfAborted();
        const result = await requestApi("/api/analyze-thrp/stream",
            { ...fields, ...settings, algo: shapeAlgo.value },
            { signal: controller.signal, onProgress: showThrPProgress });
        controller.signal.throwIfAborted();
        if (settings.strategy !== thrpStrategy.value) return;
        if (!Object.values(ThrPStatus).includes(result.status) || !Object.values(ThrPEngine).includes(result.engine) ||
            !Array.isArray(result.moves) || (result.move && !Object.values(ThrPAction).includes(result.move.kind)))
            throw new UiError("outdatedWasm");
        if (!fields.candidates && result.engine === ThrPEngine.JavaSafeEff && !result.move) {
            useWinrate = true;
            return;
        }
        if (result.engine === ThrPEngine.JavaSafeEff || result.engine === ThrPEngine.NN) {
            clearThrPResult();
            thrpResult = result;
            candidateCount = result.candidateCount;
            setMessage(analysisMessage, result.engine === ThrPEngine.NN ? (result.move ? "thrpNN" : "thrpNNNoMove") : (result.move ? "thrpSafeEff" : "thrpJavaNoMove"));
            return;
        }
        if (!fields.candidates && (result.status === ThrPStatus.UnsupportedBoard ||
            (!details && !result.move && (result.status === ThrPStatus.TooManyLayouts || result.status === ThrPStatus.QueryLimit)))) {
            useWinrate = true;
            return;
        }
        const deferred = result.status === ThrPStatus.ProofOnly || result.status === ThrPStatus.TooManyLayouts;
        let status;
        if (result.status === ThrPStatus.ProofOnly)
            status = "thrpProvedOptimal";
        else if (result.status === ThrPStatus.UnsupportedBoard)
            status = "thrpUnsupportedCandidates";
        else if (result.status === ThrPStatus.TooManyLayouts)
            status = result.move ? "thrpProvedTooManyLayouts" : "tooManyLayouts";
        else if (result.status === ThrPStatus.QueryLimit) {
            if (result.reason === ThrPReason.Proved) status = "thrpProvedOptimalAtLimit";
            else status = result.move ? "thrpLimitReached" : "thrpLimitNoMove";
        } else if (!result.move)
            status = result.wins > 0 ? "thrpBoardComplete" : result.minThrPPercent ? "thrpNoOpening" : "thrpNoMove";
        else {
            status = { [ThrPReason.Proved]: "thrpProvedOptimal", [ThrPReason.Searched]: "thrpBruteforcedOptimal" }[result.reason];
            if (status === undefined) throw new UiError("outdatedWasm");
        }
        if ((deferred && !result.move) || result.status === ThrPStatus.UnsupportedBoard) clearThrPResult();
        else {
            thrpResult = result;
            thrpDetailsRequest = deferred ? fields : null;
        }
        if (deferred) setMessage(analysisMessage, status, "", result.candidateCount);
        else if (result.status === ThrPStatus.UnsupportedBoard) setMessage(analysisMessage, status);
        else setMessage(analysisMessage, "thrpWork", "", status, result.rootNodes, result.rootDomCalls, result.searchDomCalls, result.minThrPPercent);
    } catch (error) {
        if (controller.signal.aborted) setMessage(analysisMessage, "thrpStopped");
        else if (fields.clicks === undefined && error.key === ApiError.ThrPClicks) {
            setMessage(analysisMessage, "");
            const input = byId("thrp-clicks");
            input.value = "";
            thrpDialog.showModal();
            input.focus();
        }
        else setErrorMessage(analysisMessage, error);
    } finally {
        clearTimeout(stopButtonTimer);
        thrpController = null;
        operationBusy = false;
        if (useWinrate) await requestSearch();
        else render();
    }
}
