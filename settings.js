byId("open-settings").addEventListener("click", () => settingsDialog.showModal());
const language = byId("language");
language.addEventListener("change", () => {
    applyLanguage(language.value);
    updateEffForm();
    render();
});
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

probabilityDisplay.addEventListener("change", () => {
    updateProbabilities();
    renderProbabilities();
});
const thrpStrategy = byId("thrp-strategy");
function updateThrPStrategy() {
    byId("thrp-nn-hint").hidden = thrpStrategy.value !== "nn";
}
thrpStrategy.addEventListener("change", () => {
    clearThrPResult();
    updateThrPStrategy();
    render();
});
updateThrPStrategy();

function updatePolicySettings() {
    byId("brute-settings").hidden = !bruteEnabled.checked;
    byId("endgame-max-threads-row").hidden = !endgameMultithread.checked;
    for (const input of [endgameCandidateLimit, endgameCheckAllMoves, endgameMultithread]) input.disabled = !bruteEnabled.checked;
    endgameMaxThreads.disabled = !bruteEnabled.checked || !endgameMultithread.checked;
}
for (const input of [coordinateDisplay, cellSizeSetting]) input.addEventListener("change", resizeBoard);

// 切换地址前固定资源根目录，避免相对路径随当前环境变化。
document.querySelector("base").href = document.baseURI;
const storagePrefix = "mss:" + document.baseURI + ":";
const environmentKey = storagePrefix + "environment";

function isEfficiency() {
    return environment.value === "efficiency";
}

bruteEnabled.checked = Number(endgameCandidateLimit.value) > 0;
endgameCheckAllMoves.value = endgameCheckAllMoves.dataset.all === "checked" ? "all" : "best";

const winrateSettings = [];
for (const input of document.querySelectorAll("#settings-winrate input, #settings-winrate select")) {
    const property = input.type === "checkbox" ? "checked" : "value";
    winrateSettings.push({ input, property, initial: input[property] });
    input.addEventListener("change", () => {
        clearThrPResult();
        if (input === shapeAlgo) scheduleProbabilityUpdate(true);
        else search.clear();
        if (input === bruteEnabled || input === endgameMultithread) updatePolicySettings();
        if (mode === "analysis" && selectedCell >= 0 && [shapeAlgo, templatePrefix, ltrEventLimit].includes(input))
            requestDetail(selectedCell);
        render();
        if (input.checkValidity()) localStorage.setItem(storagePrefix + environment.value + "." + input.id, input[property]);
    });
}

function loadWinrateSettings(name) {
    for (const { input, property, initial } of winrateSettings) {
        const saved = localStorage.getItem(storagePrefix + name + "." + input.id);
        if (saved === null) input[property] = initial;
        else input[property] = property === "checked" ? saved === "true" : saved;
    }
    updatePolicySettings();
}

function selectEnvironment(name) {
    environment.value = name;
    const efficiency = isEfficiency();
    document.title = efficiency ? "MSS · Efficiency" : "MSS · Winrate";
    for (const element of document.querySelectorAll("[data-efficiency-only]")) element.hidden = !efficiency;
    byId("settings-category-eff").disabled = !efficiency;
    byId("settings-category-thrp").disabled = !efficiency;
    byId("settings-category-" + (efficiency ? "thrp" : "winrate")).checked = true;
    setLocalizedText(byId("settings-tab-winrate"), efficiency ? "fallbackSolver" : "winrateSolver");
    loadWinrateSettings(name);

    localStorage.setItem(environmentKey, name);
    if (location.protocol !== "file:") {
        const url = new URL(name + "/", document.baseURI);
        if (efficiency) url.hash = location.hash;
        history.replaceState(null, "", url);
    }
}

environment.addEventListener("change", () => {
    selectEnvironment(environment.value);
    if (mode === "reviewer") return openPlay();
    clearThrPResult();
    scheduleProbabilityUpdate();
    render();
});

const environmentPath = location.pathname.match(/\/(efficiency|winrate)\/(?:index\.html)?$/);
applyLanguage(language.value);
selectEnvironment(location.hash.startsWith("#review=") ? "efficiency" :
    environmentPath?.[1] ?? localStorage.getItem(environmentKey) ?? "efficiency");
