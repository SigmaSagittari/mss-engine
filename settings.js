import {isBeginner} from "./config.js?t=1798608256";
import {byId, setLocalizedText} from "./view.js?t=1798608256";
import {applyLanguage} from "./i18n.js?t=1798608256";

const environment = byId("environment");
const settingsDialog = byId("settings-dialog");
const templatePrefix = byId("template-prefix");
const bruteEnabled = byId("endgame-enabled");
const endgameCandidateLimit = byId("endgame-candidate-limit");
const endgameCacheMemoryLimit = byId("endgame-cache-memory-limit");
const endgameCheckAllMoves = byId("endgame-check-all-moves");
const multithreadEnabled = byId("multithread-enabled");
const maxThreads = byId("max-threads");
const storagePrefix = "mss:0.18:";
const environmentKey = storagePrefix + "environment";

const language = byId("language");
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

const thrpStrategy = byId("thrp-strategy");
const score = byId("thrp-score-table");
let scoreKey;

export function syncScoring(board) {
    const beginner = board && isBeginner(board);
    const key = storagePrefix + score.id + (beginner ? ".beginner" : ".exp");
    if (key === scoreKey) return;
    scoreKey = key;
    const saved = localStorage.getItem(key) ?? localStorage.getItem(storagePrefix + score.id);
    score.value = "Eff";
    for (const option of score.options) {
        option.disabled = option.hidden = !(beginner || option.value === "Eff");
        if (!option.disabled && option.value === saved) score.value = saved;
    }
}

function updateThrPStrategy() {
    byId("thrp-nn-hint").hidden = thrpStrategy.value !== "nn";
}
function updatePolicySettings() {
    byId("brute-settings").hidden = !bruteEnabled.checked;
    for (const input of [endgameCandidateLimit, endgameCacheMemoryLimit, endgameCheckAllMoves]) input.disabled = !bruteEnabled.checked;
    byId("max-threads-row").hidden = !multithreadEnabled.checked;
    maxThreads.disabled = !multithreadEnabled.checked;
}
function isEfficiency() {
    return environment.value === "efficiency";
}

const winrateSettings = [];
function loadWinrateSettings(name) {
    for (const { input, property, initial } of winrateSettings) {
        const saved = localStorage.getItem(storagePrefix + name + "." + input.id);
        if (saved === null) input[property] = initial;
        else input[property] = property === "checked" ? saved === "true" : saved;
    }
}

function selectEnvironment(name) {
    environment.value = name;
    const efficiency = isEfficiency();
    document.title = efficiency ? "MSS · Efficiency" : "MSS · Winrate";
    for (const element of document.querySelectorAll("[data-efficiency-only]")) element.hidden = !efficiency;
    for (const element of document.querySelectorAll("[data-winrate-only]")) element.hidden = efficiency;
    byId("settings-category-thrp").disabled = !efficiency;
    byId("settings-category-" + (efficiency ? "thrp" : "winrate")).checked = true;
    setLocalizedText(byId("settings-tab-winrate"), efficiency ? "fallbackSolver" : "winrateSolver");
    loadWinrateSettings(name);
    localStorage.setItem(environmentKey, name);
    updateSettings();
}

function updateSettings() {
    updateThrPStrategy();
    updatePolicySettings();
    applyLanguage(language.value);
}

export function initSettings(info, refresh) {
    const hint = byId("thrp-score-description");
    const ceffHelp = byId("thrp-ceff-help");
    const beginner = byId("thrp-min-percent");
    const cus = byId("thrp-cus-min-percent");
    const target = byId("thrp-target-percent");
    function updateScoreHint() {
        const unified = score.value === "ThrP";
        target.closest("label").hidden = !unified;
        beginner.closest("label").hidden = cus.closest("label").hidden = unified;
        ceffHelp.hidden = score.value !== "Ceff";
        if (score.value === "Eff") return setLocalizedText(hint, "thrpExpTip");
        if (score.value === "Ceff") return setLocalizedText(hint, "thrpCeffTip");
        if (score.value === "ZiniMatch") return setLocalizedText(hint, "thrpMatchTip");
        const n = target.valueAsNumber;
        if (target.validity.valid && Number.isFinite(n))
            setLocalizedText(hint, "thrpTargetTip", n);
    }
    byId("open-settings").addEventListener("click", () => {
        updateScoreHint();
        settingsDialog.showModal();
    });
    target.addEventListener("input", updateScoreHint);
    score.addEventListener("change", () => {
        localStorage.setItem(scoreKey, score.value);
        updateScoreHint();
        refresh("solver");
    });
    byId("build-time").textContent = info.buildTime;
    templatePrefix.max = info.templateCount;
    templatePrefix.value = Math.min(100, info.templateCount);
    bruteEnabled.checked = true;
    const singleThread = info.maxThreads <= 1;
    byId("settings-category-threads").disabled = singleThread;
    byId("settings-tab-threads").hidden = singleThread;
    maxThreads.max = info.maxThreads;
    maxThreads.value = Math.min(5, info.maxThreads);
    multithreadEnabled.checked = !singleThread;
    for (const input of settingsDialog.querySelectorAll("input:not([type=radio]), select")) {
        if (input === score) continue;
        const separate = input.closest("#settings-winrate");
        const key = () => storagePrefix + (separate ? environment.value + "." : "") + input.id;
        const property = input.type === "checkbox" ? "checked" : "value";
        const initial = input[property];
        if (separate) winrateSettings.push({input, property, initial});
        else if (localStorage.getItem(key()) !== null)
            input[property] = property === "checked" ? localStorage.getItem(key()) === "true" : localStorage.getItem(key());
        input.addEventListener("change", () => {
            if (!input.checkValidity() || input.value === "") {
                input[property] = localStorage.getItem(key()) ?? initial;
                if (input === target) updateScoreHint();
                return;
            }
            localStorage.setItem(key(), input[property]);
            updateSettings();
            refresh(separate || input.closest("#settings-thrp") || input.closest("#settings-threads") ? "solver" : input.id);
        });
    }
    if (singleThread) multithreadEnabled.checked = false;
    else if (maxThreads.valueAsNumber > info.maxThreads || !maxThreads.checkValidity()) maxThreads.value = Math.min(5, info.maxThreads);
    environment.onchange = () => {
        selectEnvironment(environment.value);
        refresh("environment");
    };
    selectEnvironment(localStorage.getItem(environmentKey) ?? "efficiency");
}

export {isEfficiency};
