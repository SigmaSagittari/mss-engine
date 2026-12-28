import {byId, setLocalizedText} from "./view.js?t=1798423853";
import {applyLanguage} from "./i18n.js?t=1798423853";

const environment = byId("environment");
const settingsDialog = byId("settings-dialog");
const templatePrefix = byId("template-prefix");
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
const aggressionSlider = byId("thrp-aggression-slider");
const aggression = byId("thrp-aggression");
const aggressionValue = byId("thrp-aggression-value");
const automatic = byId("thrp-auto");
let manual;

export function networkConfig() {
    const lambda = Math.min(1.20, Math.max(0.15, -Math.log(1 - manual / 100)));
    return {auto:automatic.checked, lambda};
}

export function displayAggressiveness(lambda) {
    if (!aggression.disabled) return;
    aggressionValue.value = !automatic.disabled && Number.isFinite(lambda) && lambda > 0
        ? Math.min(70, Math.max(14, Math.round((1 - Math.exp(-lambda)) * 100))) : "";
}

function updateAggressionMode() {
    aggressionSlider.hidden = aggression.disabled = aggressionValue.disabled = automatic.checked || automatic.disabled;
    if (aggression.disabled) return displayAggressiveness();
    aggressionValue.value = aggression.value = manual;
}

function updateThrPStrategy() {
    byId("thrp-aggression-row").hidden = byId("thrp-nn-hint").hidden = thrpStrategy.value !== "nn";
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
    automatic.disabled = !info.conditional;
    const aggressionKey = storagePrefix + "thrp-aggression-percent";
    const saved = Number(localStorage.getItem(aggressionKey));
    manual = Number.isInteger(saved) && saved >= aggression.min && saved <= aggression.max
        ? saved : Number(aggression.defaultValue);
    aggression.addEventListener("input", () => {
        if (!aggression.disabled) aggressionValue.value = aggression.value;
    });
    function changeAggression({target}) {
        if (target.disabled) return;
        if (target.value === "" || !target.checkValidity()) {
            target.value = manual;
            return;
        }
        manual = target.valueAsNumber;
        aggressionValue.value = aggression.value = manual;
        localStorage.setItem(aggressionKey, manual);
        refresh("solver");
    }
    aggression.addEventListener("change", changeAggression);
    aggressionValue.addEventListener("change", changeAggression);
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
    templatePrefix.max = info.templateCount;
    templatePrefix.value = Math.min(100, info.templateCount);
    bruteEnabled.checked = true;
    endgameMaxThreads.max = info.maxThreads;
    endgameMaxThreads.value = Math.min(5, info.maxThreads);
    endgameMultithread.checked = info.maxThreads > 1;
    endgameMultithread.closest("label").hidden = info.maxThreads === 1;
    for (const input of settingsDialog.querySelectorAll("input:not([type=radio]), select")) {
        if (input === aggression || input === aggressionValue) continue;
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
            if (input === automatic) updateAggressionMode();
            localStorage.setItem(key(), input[property]);
            updateSettings();
            refresh(separate || input.closest("#settings-thrp") ? "solver" : input.id);
        });
    }
    updateAggressionMode();
    environment.onchange = () => {
        selectEnvironment(environment.value);
        refresh("environment");
    };
    selectEnvironment(localStorage.getItem(environmentKey) ?? "efficiency");
}

export {isEfficiency};
