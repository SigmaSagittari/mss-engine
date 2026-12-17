import {byId, setLocalizedText} from "./view.js";
import {applyLanguage} from "./i18n.js";
import {request} from "./api.js";

const environment = byId("environment");
const settingsDialog = byId("settings-dialog");
const templatePrefix = byId("template-prefix");
const shapeAlgo = byId("shape-algo");
const bruteEnabled = byId("endgame-enabled");
const endgameCandidateLimit = byId("endgame-candidate-limit");
const endgameCacheMemoryLimit = byId("endgame-cache-memory-limit");
const endgameCheckAllMoves = byId("endgame-check-all-moves");
const endgameMultithread = byId("endgame-multithread");
const endgameMaxThreads = byId("endgame-max-threads");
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
function updateThrPStrategy() {
    byId("thrp-nn-hint").hidden = thrpStrategy.value !== "nn";
}
function updatePolicySettings() {
    byId("brute-settings").hidden = !bruteEnabled.checked;
    byId("endgame-max-threads-row").hidden = !endgameMultithread.checked;
    for (const input of [endgameCandidateLimit, endgameCacheMemoryLimit, endgameCheckAllMoves, endgameMultithread]) input.disabled = !bruteEnabled.checked;
    endgameMaxThreads.disabled = !bruteEnabled.checked || !endgameMultithread.checked;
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
    if (endgameMaxThreads.max === "1") endgameMultithread.checked = false;
    updatePolicySettings();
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
}

function updateSettings() {
    updateThrPStrategy();
    updatePolicySettings();
    applyLanguage(language.value);
}

export async function initSettings(info, refresh) {
    const score = byId("thrp-score-table");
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
    score.addEventListener("change", updateScoreHint);
    byId("build-time").textContent = info.buildTime;
    shapeAlgo.value = info.shapeAlgo;
    templatePrefix.max = info.templateCount;
    templatePrefix.value = Math.min(100, info.templateCount);
    bruteEnabled.checked = true;
    endgameMaxThreads.max = info.maxThreads;
    endgameMaxThreads.value = Math.min(5, info.maxThreads);
    endgameMultithread.checked = info.maxThreads > 1;
    endgameMultithread.closest("label").hidden = info.maxThreads === 1;
    for (const input of settingsDialog.querySelectorAll("input:not([type=radio]), select")) {
        const separate = input.closest("#settings-winrate");
        const key = () => storagePrefix + (separate ? environment.value + "." : "") + input.id;
        const property = input.type === "checkbox" ? "checked" : "value";
        const initial = input[property];
        if (separate) winrateSettings.push({input, property, initial});
        else if (localStorage.getItem(key()) !== null)
            input[property] = property === "checked" ? localStorage.getItem(key()) === "true" : localStorage.getItem(key());
        input.addEventListener("change", async () => {
            if (!input.checkValidity() || input.value === "") {
                input[property] = localStorage.getItem(key()) ?? initial;
                if (input === target) updateScoreHint();
                return;
            }
            localStorage.setItem(key(), input[property]);
            updateSettings();
            if (input === shapeAlgo) await request("settings", {shapeAlgo: input.value});
            refresh(input === shapeAlgo ? "shape" : input.closest("#settings-thrp,#settings-winrate") ? "solver" : input.id);
        });
    }
    function select(name) {
        selectEnvironment(name);
        updateSettings();
        return request("settings", {shapeAlgo: shapeAlgo.value});
    }
    environment.onchange = async () => {
        const previous = shapeAlgo.value;
        await select(environment.value);
        refresh(previous === shapeAlgo.value ? "environment" : "shape");
    };
    await select(localStorage.getItem(environmentKey) ?? "efficiency");
}

export {isEfficiency};
