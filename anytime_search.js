const search = new AnalysisStream("/api/anytime-search", renderAnalysisButton);

function renderAnalysisButton() {
    const { controller, result } = search;
    const starting = controller && result?.engine === undefined;
    const running = controller && !starting && !result.finished && !result.limitReached;
    analysisButton.disabled = (operationBusy && !thrpController) || starting || (mode === "play" && (playState.lost || playState.won));
    analysisButton.dataset.i18n = thrpController ? "stopThrP" : running ? result.paused ? "resumeSearch" : "pauseSearch" : "startAnalysis";
    analysisButton.textContent = tr(analysisButton.dataset.i18n);
}

function updateSearch(result) {
    if (result.engine !== undefined && !Object.values(SearchEngine).includes(result.engine))
        throw new UiError("outdatedWasm");
    // 暂停期间重复推送无需刷新。
    if (JSON.stringify(result) === JSON.stringify(search.result)) return;
    search.samples.push({ time: performance.now(), count: result.nodes });
    search.show(result);
    if (result.finished || result.limitReached) search.stop();
}

async function pauseSearch() {
    const { controller, startRequest } = search;
    if (!controller) return;
    try {
        await startRequest;
    } catch {
        return; // 搜索启动失败由 AnalysisStream.start 报告。
    }
    if (search.controller === controller && !search.result?.paused)
        await post("/api/anytime-search/control", { action: SearchAction.Pause });
}

async function requestSearch() {
    try {
        if (search.controller) {
            if (search.result?.paused) {
                search.samples = [{ time: performance.now(), count: search.result.nodes }];
                await post("/api/anytime-search/control", { action: SearchAction.Resume });
            } else {
                await pauseSearch();
            }
            return;
        }
        clearThrPResult();
        const config = searchConfig();
        await search.start(() => ({ ...boardSnapshot(activeState()), ...config }), updateSearch);
    } catch (error) {
        setErrorMessage(analysisMessage, error);
        render();
    }
}
