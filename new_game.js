import {byId} from "./view.js?t=1797996023";
import {tr} from "./i18n.js?t=1797996023";
import {isEfficiency} from "./settings.js?t=1797996023";
import {showZntDistribution} from "./znt.js?t=1797996023";
import {request,interruptible} from "./api.js?t=1797996023";

const dialog = byId("new-dialog");
const form = byId("new-form");
const difficulty = byId("difficulty");
const custom = byId("custom-settings");
const threshold = byId("eff-znt");
const exact = byId("eff-dom");
const seed = byId("rng-seed");
const progress = byId("eff-progress");
const sizes = {beginner: [9,9,10], intermediate: [16,16,40], advanced: [16,30,99]};
const warnings = {beginner: 200, intermediate: 180, advanced: 160};
const margins = {beginner: 2, intermediate: 4, advanced: 9, custom: 1};
let active = null;
let current = null;

function targetRatio() {
    const text = threshold.value.trim();
    if (!text || !isEfficiency()) return null;
    const fields = text.match(/^(\d+)(?:\.(\d+))?\s*(%|\/\s*\d+)?$/);
    if (!fields) return false;
    const [, integer, decimals = "", suffix = ""] = fields;
    const numerator = Number(integer + decimals);
    const scale = 10 ** decimals.length;
    const divisor = suffix.startsWith("/") ? Number(suffix.slice(1)) :
        suffix === "%" || numerator >= 10 * scale ? 100 : 1;
    const denominator = scale * divisor;
    if (!numerator || !denominator || Math.max(numerator, denominator) > 2147483647) return false;
    return {numerator, denominator};
}

function updateForm() {
    const level = difficulty.value;
    custom.hidden = custom.disabled = level !== "custom";
    byId("mines").max = byId("rows").value * byId("cols").value - 1;
    const ratio = targetRatio();
    threshold.setCustomValidity(ratio === false ? tr("invalidEffInput") : "");
    threshold.placeholder = warnings[level] ?? tr("noEffLimit");
    threshold.classList.toggle("eff-inactive", !ratio);
    byId("eff-znt-warning").hidden = !ratio || 100 * ratio.numerator / ratio.denominator <= (warnings[level] ?? 160);
    exact.disabled = !ratio;
}

function randomSeed() {
    return Array.from(crypto.getRandomValues(new Uint8Array(16)), byte => byte.toString(16).padStart(2, "0")).join("");
}

export function initNewGame(start, getSeed, fail) {
    const reuse = byId("reuse-seed");
    reuse.onclick = () => seed.value = getSeed();
    difficulty.onchange = () => {
        threshold.value = "";
        exact.checked = difficulty.value !== "custom";
        updateForm();
    };
    form.oninput = updateForm;
    threshold.addEventListener("focus", () => {
        if (!threshold.value && custom.hidden) {
            threshold.value = warnings[difficulty.value];
            threshold.select();
            updateForm();
        }
    });
    byId("open-znt").onclick = () => {
        const ratio = targetRatio();
        showZntDistribution(custom.hidden ? difficulty.value : "intermediate",
            ratio ? 100 * ratio.numerator / ratio.denominator : undefined);
    };
    function open() {
        seed.value = "";
        progress.textContent = "";
        reuse.disabled = !getSeed();
        updateForm();
        dialog.showModal();
    }
    byId("new-game").onclick = open;
    dialog.onclose = () => {
        if (active && !dialog.open) {
            active = null;
            request("play/eff/stop").catch(fail);
        }
    };
    async function launch(options, initial) {
        const {board, target, extraClicks} = options;
        const job = {};
        active = job;
        const controls = [...form.querySelectorAll("input, select, button:not([data-close])")];
        for (const control of controls) control.disabled = true;
        try {
            if (target) {
                await request("play/eff/start", {...board, seed: initial || randomSeed(), target, extraClicks});
                while (active === job && dialog.open) {
                    const p = await request("play/eff/advance", interruptible ? {} : {attemptBudget:512}, data => {
                        progress.textContent = tr("effProgress",data.attempts,extraClicks ? data.domCalls : null);
                    });
                    if (active !== job) return;
                    progress.textContent = tr("effProgress", p.attempts, extraClicks ? p.domCalls : null);
                    if (p.status === "Found") break;
                }
            }
            if (active !== job || (target && !dialog.open)) return;
            await start(target ? "play/eff/accept" : "play/new", target ? {} : {...board, seed: initial || undefined});
            current = options;
            active = null;
            dialog.close();
        } catch (error) {
            progress.textContent = tr("requestFailed");
            fail(error);
        } finally {
            if (active === job) active = null;
            for (const control of controls) control.disabled = false;
            reuse.disabled = !getSeed();
            updateForm();
        }
    }
    form.onsubmit = event => {
        event.preventDefault();
        const level = difficulty.value;
        const [rows, cols, mines] = sizes[level] ?? ["rows","cols","mines"].map(id => byId(id).valueAsNumber);
        launch({board: {rows, cols, mines}, target: targetRatio(), extraClicks: exact.checked ? margins[level] : 0}, seed.value);
    };
    return {
        reset() { current = null; },
        async restart({rows, cols, mines}) {
            const options = current ?? {board: {rows, cols, mines}};
            if (options.target && isEfficiency()) {
                dialog.hidden = true;
                open();
                const reveal = setTimeout(() => dialog.hidden = false, 300);
                try {
                    await launch(options);
                } finally {
                    clearTimeout(reveal);
                    dialog.hidden = false;
                }
            } else launch({board: options.board});
        }
    };
}
