class AnytimeSearch {
    constructor() {
        this.controller = null;
        this.startRequest = null;
        this.stopQueue = Promise.resolve();
        this.result = null;
        this.moves = new Map();
        this.samples = [];
    }

    render() {
        renderAnalysisButton();
        const cutoff = performance.now() - 1000;
        while (this.samples.length > 1 && this.samples[1].time <= cutoff) this.samples.shift();
        renderAnalysisResult();
        renderDetail();
    }

    stop() {
        if (!this.controller) return;
        this.controller.abort();
        this.controller = null;
        this.startRequest = null;
        this.stopQueue = this.stopQueue.then(() => requestApi("/api/anytime-search/stop")).catch((error) => setErrorMessage(analysisMessage, error));
    }

    clear() {
        this.stop();
        this.result = null;
        this.moves.clear();
        if (selectedCell < 0) resetCellDetail();
    }

    update(result) {
        if (result.engine !== undefined && !Object.values(SearchEngine).includes(result.engine))
            throw new UiError("outdatedWasm");
        // 暂停期间重复推送无需刷新。
        if (JSON.stringify(result) === JSON.stringify(this.result)) return;
        this.samples.push({ time: performance.now(), count: result.nodes });
        const changed = new Set(this.moves.keys());
        this.result = result;
        if (result.candidateCount !== undefined) candidateCount = result.candidateCount;
        this.moves = new Map(result.moves.map((move) => [move.cell, move]));
        renderCandidateList();
        for (const cell of this.moves.keys()) changed.add(cell);
        const state = activeState();
        for (const cell of changed) updateCell(boardElement.children[cell], cell, state);
        if (result.finished || result.limitReached) this.stop();
        updateDetailSelection();
        this.render();
    }

    async pause() {
        const { controller, startRequest } = this;
        if (!controller) return;
        try {
            await startRequest;
        } catch {
            return; // 搜索启动失败由 start 报告。
        }
        if (this.controller === controller && !this.result?.paused)
            await requestApi("/api/anytime-search/control", { action: SearchAction.Pause });
    }

    async start(fields) {
        this.result = null;
        this.moves.clear();
        if (selectedCell < 0) resetCellDetail();
        resetCandidateSelection();
        this.samples = [{ time: performance.now(), count: 0 }];
        const controller = new AbortController();
        this.controller = controller;
        render();
        const timer = setInterval(() => this.render(), 100);
        controller.signal.addEventListener("abort", () => clearInterval(timer), { once: true });
        this.startRequest = this.stopQueue.then(() => {
            if (this.controller === controller)
                return requestApi("/api/anytime-search/start", fields(), { signal: controller.signal });
        });
        try {
            const updates = await this.startRequest;
            if (this.controller !== controller) return;
            for await (const result of updates) this.update(result);
        } catch (error) {
            if (!controller.signal.aborted) setErrorMessage(analysisMessage, error);
        } finally {
            clearInterval(timer);
            if (this.controller === controller) {
                this.controller = null;
                this.startRequest = null;
                this.render();
            }
        }
    }
}

function searchConfig() {
    const limit = bruteEnabled.checked ? Number(endgameCandidateLimit.value) : 0;
    if (bruteEnabled.checked && (!Number.isInteger(limit) || limit < 1 || limit > 2147483647)) throw new UiError("positiveBruteLimit");
    const maxThreads = limit > 0 && endgameMultithread.checked ? Number(endgameMaxThreads.value) : 1;
    if (!Number.isInteger(maxThreads) || maxThreads < 1 || maxThreads > 2147483647) throw new UiError(ApiError.ThreadLimit);
    const nodes = Number(policyNodeBudget.value);
    const width = searchWidths.map((input) => Number(input.value));
    if (!Number.isInteger(nodes) || (nodes !== -1 && nodes < 1) || nodes > 2147483647) throw new UiError(ApiError.NodeLimit);
    if (width.some((value) => !Number.isInteger(value) || value < 1 || value > 2147483647)) throw new UiError(ApiError.SearchWidth);
    return { ...templateRiskSettings(), limit, maxThreads, nodeBudget: nodes, rootWidth: width[0], middleWidth: width[1], deepWidth: width[2], algo: shapeAlgo.value, multiThread: endgameMultithread.checked, checkAllMoves: endgameCheckAllMoves.value === "all" };
}

const search = new AnytimeSearch();

function renderAnalysisButton() {
    const { controller, result } = search;
    const starting = controller && result?.engine === undefined;
    const running = controller && !starting && !result.finished && !result.limitReached;
    analysisButton.disabled = (operationBusy && !thrpController) || starting || (mode === "play" && (playState.lost || playState.won));
    analysisButton.dataset.i18n = thrpController ? "stopThrP" : running ? result.paused ? "resumeSearch" : "pauseSearch" : "startAnalysis";
    analysisButton.textContent = tr(analysisButton.dataset.i18n);
}

async function requestSearch() {
    try {
        if (search.controller) {
            if (search.result?.paused) {
                search.samples = [{ time: performance.now(), count: search.result.nodes }];
                await requestApi("/api/anytime-search/control", { action: SearchAction.Resume });
            } else {
                await search.pause();
            }
            return;
        }
        clearThrPResult();
        const config = searchConfig();
        await search.start(() => ({ ...analysisSnapshot(activeState()), ...config }));
    } catch (error) {
        setErrorMessage(analysisMessage, error);
        render();
    }
}
