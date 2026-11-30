// 普通分析串行引用同一个计算 ID；候选标记 G 不改变观测约束。
function calculate(state, options = {}) {
    const config = { algo: shapeAlgo.value };
    if (options.risk) Object.assign(config, templateRiskSettings());
    const snapshot = { ...boardSnapshot(state, /[G*]/g), algo: config.algo };
    const key = JSON.stringify(snapshot);
    const includeProbabilities = options.includeProbabilities ?? true;
    const highlight = options.highlight;
    const task = async () => {
        const cached = cachedAnalysis && cachedAnalysis.key === key ? cachedAnalysis : null;
        if (cached && options.cell === undefined && (!includeProbabilities || cached.data.probabilities) && (!highlight || cached.data[highlight]))
            return cached.data;
        const input = cached ? { analysisId: cached.data.analysisId } : snapshot;
        const result = await requestApi("/api/analyze", { ...input, ...config, ...options, includeProbabilities });
        cachedAnalysis = { key, data: { ...cached?.data, ...result } };
        return options.cell === undefined ? cachedAnalysis.data : result;
    };
    const result = analysisRequestQueue.then(task, task);
    analysisRequestQueue = result;
    if (!highlight) return result;
    return result.then(data => {
        const active = activeState();
        if (highlight === highlightDisplay.value && !(mode === "play" && (active.lost || active.won)) &&
            key === JSON.stringify({ ...boardSnapshot(active, /[G*]/g), algo: shapeAlgo.value }))
            showHighlight(data[highlight]);
        return data;
    });
}

function templateRiskSettings() {
    const prefix = Number(templatePrefix.value);
    const eventLimit = Number(ltrEventLimit.value);
    if (!Number.isInteger(prefix) || prefix < 1 || prefix > Number(templatePrefix.max)) throw new UiError(ApiError.TemplatePrefix);
    if (!Number.isInteger(eventLimit) || eventLimit < 1 || eventLimit > 2147483647) throw new UiError(ApiError.LtrEventLimit);
    return { templatePrefix: prefix, ltrEventLimit: eventLimit };
}

let detailRequest = 0;
let detailData = null;

function setDetail(data, message = "", ...args) {
    detailData = data;
    setLocalizedText(detailStatus, message, ...args);
    renderDetail();
}

function clearDetail() {
    ++detailRequest;
    selectedCell = -1;
    setDetail(null);
}

async function requestDetail(cell) {
    if (mode !== "analysis") return;
    const request = ++detailRequest;
    const state = analysisState;
    const groupDetail = highlightDisplay.value;
    const revealed = state.cells[cell] >= "0" && state.cells[cell] <= "8";
    if (revealed && !groupDetail) {
        setDetail({ cell, probability: 0, observe: null, groupDetail });
        return;
    }
    if (!detailData) setDetail(null, "reading");
    try {
        const data = await calculate(state, { cell, includeProbabilities: false, risk: !revealed, groupDetail });
        if (request === detailRequest && mode === "analysis" && analysisState === state) {
            candidateCount = data.candidateCount;
            setDetail({ ...data, cell, groupDetail });
            renderAnalysisResult();
        }
    } catch (error) {
        if (request === detailRequest) {
            const message = localizedError(error);
            setDetail(null, message.key, ...message.args);
        }
    }
}

function openAnalysis(board, message = "") {
    clearThrPResult();
    boardPresses.clear();
    analysisState = board ?? { ...boardSnapshot(playState), clicks: playState.clicks, playerFlags: new Set(playState.playerFlags) };
    mode = "analysis";
    hoveredCell = -1;
    analysisBrush = null;
    scheduleProbabilityUpdate();
    render();
    setMessage(boardMessage, message, message ? "success" : "");
}

function scheduleProbabilityUpdate(keepPrevious = false) {
    if (!keepPrevious) clearDetail();
    search.clear();
    const revision = ++probabilityRevision;
    const includeProbabilities = probabilityDisplay.checked;
    const state = activeState();
    const finished = mode === "play" && (state.lost || state.won);
    probabilityPending = includeProbabilities && !finished;
    if (!keepPrevious || !probabilityPending) probabilities = null;
    if (!probabilityPending) candidateCount = "";
    if (!keepPrevious || finished) showHighlight();
    if (finished || (!includeProbabilities && !highlightDisplay.value))
        return;
    probabilityUpdateQueue = probabilityUpdateQueue.then(async () => {
        const highlight = highlightDisplay.value;
        if (revision !== probabilityRevision || (!includeProbabilities && !highlight))
            return;
        try {
            const result = await calculate(state, { includeProbabilities, highlight });
            if (revision !== probabilityRevision)
                return;
            if (includeProbabilities) {
                // 编辑器可以清除个别格的显示值，计算缓存仍保留完整结果。
                probabilities = result.probabilities.slice();
                candidateCount = result.candidateCount;
            }
            probabilityPending = false;
            render();
        } catch (error) {
            if (revision !== probabilityRevision || (!includeProbabilities && highlight !== highlightDisplay.value))
                return;
            probabilities = null;
            probabilityPending = false;
            if (includeProbabilities) candidateCount = "";
            if (highlight && highlight === highlightDisplay.value) showHighlight();
            render();
            setErrorMessage(boardMessage, error);
        }
    });
}

function editAnalysisCells(targets, value, firstStrokeEdit = false) {
    const previous = analysisState.cells;
    const changed = [...targets].filter(cell => previous[cell] !== value);
    if (!changed.length) return changed;
    const cells = previous.split("");
    const revealed = /[0-8]/.test(value);
    const hidden = value === "?" || value === "G";
    let observationChanged = !hidden;
    let clicks = analysisState.clicks;
    for (const cell of changed) {
        const wasHidden = previous[cell] === "?" || previous[cell] === "G";
        observationChanged ||= !wasHidden;
        if (revealed || /[0-8]/.test(previous[cell])) clicks = null;
        if (revealed) analysisState.playerFlags.delete(cell);
        if (hidden && probabilities && !wasHidden)
            probabilities[cell] = undefined;
        cells[cell] = value;
    }
    analysisState = { ...analysisState, cells: cells.join(""), clicks };
    if (observationChanged) ++probabilityRevision;
    if (firstStrokeEdit) {
        ++detailRequest;
        clearThrPResult();
        search.clear();
    }
    return changed;
}

function finishAnalysisEdit(previous) {
    if (previous === analysisState.cells) return;
    clearThrPResult();
    if (previous.replaceAll("G", "?") === analysisState.cells.replaceAll("G", "?"))
        search.clear();
    else
        scheduleProbabilityUpdate(true);
    if (selectedCell >= 0) requestDetail(selectedCell);
    render();
    setMessage(boardMessage, "editedBoard", "success");
}

let thrpResult = null;
let thrpDetailsRequest = null;

function clearThrPResult() {
    thrpResult = null;
    thrpDetailsRequest = null;
    thrpResultPanel.hidden = true;
    setMessage(analysisMessage, "");
}

function showThrPProgress(progress) {
    const key = { [ThrPPhase.Enumeration]: "thrpEnumerating", [ThrPPhase.Filtering]: progress.rootAnalyzed ? "thrpRoot" : "thrpRootNodes", [ThrPPhase.Search]: "thrpSearching" }[progress.phase];
    if (key === undefined) throw new UiError("outdatedWasm");
    setMessage(analysisMessage, key, "", progress);
}

function thrpSnapshot(clicks) {
    const state = activeState();
    const { playerFlags } = state;
    const mask = Array.from(state.cells, (_, cell) => playerFlags.has(cell) ? "1" : "0").join("");
    const snapshot = { ...boardSnapshot(state, /[G*]/g), playerFlags: mask };
    if (clicks !== null) snapshot.clicks = clicks;
    return snapshot;
}

async function requestThrPAnalysis(fields, details = false) {
    if (operationBusy || (mode === "play" && (playState.lost || playState.won)))
        return;
    if (!fields) return;
    const candidateLimitInput = document.getElementById("thrp-candidate-limit");
    const rootMemoryInput = document.getElementById("thrp-root-memory-limit");
    const domLimitInput = document.getElementById("thrp-dom-limit");
    const minThrPInput = document.getElementById("thrp-min-percent");
    const useCeff = document.getElementById("thrp-score-table").value === "ceff";
    const minThrPPercent = minThrPInput.valueAsNumber;
    if (!Number.isInteger(minThrPPercent) || !minThrPInput.validity.valid) {
        setMessage(analysisMessage, ApiError.ThrPMinPercent, "error");
        return;
    }
    const candidateLimit = candidateLimitInput.valueAsNumber;
    const rootMemoryMiB = rootMemoryInput.valueAsNumber;
    const domLimit = domLimitInput.valueAsNumber;
    if ([candidateLimitInput, rootMemoryInput, domLimitInput].some(input => !Number.isInteger(input.valueAsNumber) || !input.validity.valid)) {
        setMessage(analysisMessage, "invalidThrPLimits", "error");
        return;
    }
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
            { ...fields, algo: shapeAlgo.value, candidateLimit, rootMemoryMiB, domLimit, minThrPPercent, useCeff, stopAfterProof: !details },
            { signal: controller.signal, onProgress: showThrPProgress });
        controller.signal.throwIfAborted();
        if (!Object.values(ThrPStatus).includes(result.status))
            throw new UiError("outdatedWasm");
        if (!Object.values(ThrPEngine).includes(result.engine))
            throw new UiError("outdatedWasm");
        if (result.move && !Object.values(ThrPAction).includes(result.move.kind))
            throw new UiError("outdatedWasm");
        if (result.engine === ThrPEngine.JavaSafeEff) {
            clearThrPResult();
            thrpResult = result;
            candidateCount = result.candidateCount;
            setMessage(analysisMessage, "thrpSafeEff");
            return;
        }
        if (result.status === ThrPStatus.UnsupportedBoard ||
            (!details && !result.move && (result.status === ThrPStatus.TooManyLayouts || result.status === ThrPStatus.QueryLimit))) {
            useWinrate = true;
            return;
        }
        const deferred = result.status === ThrPStatus.ProofOnly || result.status === ThrPStatus.TooManyLayouts;
        let status;
        if (result.status === ThrPStatus.ProofOnly)
            status = "thrpProvedOptimal";
        else if (result.status === ThrPStatus.TooManyLayouts)
            status = result.move ? "thrpProvedTooManyLayouts" : "tooManyLayouts";
        else if (result.status === ThrPStatus.QueryLimit) {
            if (result.reason === ThrPReason.Proved) status = "thrpProvedOptimalAtLimit";
            else status = result.move ? "thrpLimitReached" : "thrpLimitNoMove";
        } else if (!result.move)
            status = result.wins > 0 ? "thrpBoardComplete" : "thrpNoOpening";
        else {
            status = { [ThrPReason.Proved]: "thrpProvedOptimal", [ThrPReason.Searched]: "thrpBruteforcedOptimal" }[result.reason];
            if (status === undefined) throw new UiError("outdatedWasm");
        }
        if (deferred && !result.move) clearThrPResult();
        else {
            thrpResult = result;
            thrpDetailsRequest = deferred ? fields : null;
            renderThrPResult();
        }
        if (deferred) setMessage(analysisMessage, status, "", result.candidateCount);
        else setMessage(analysisMessage, "thrpWork", "", status, result.rootNodes, result.rootDomCalls, result.searchDomCalls, result.minThrPPercent);
    } catch (error) {
        if (controller.signal.aborted) setMessage(analysisMessage, "thrpStopped");
        else if (fields.clicks === undefined && error.key === ApiError.ThrPClicks) {
            setMessage(analysisMessage, "");
            const input = document.getElementById("thrp-clicks");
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
