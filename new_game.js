import {byId} from "./view.js?t=1798516750";
import {tr} from "./i18n.js?t=1798516750";
import {isEfficiency} from "./settings.js?t=1798516750";
import {threadCount} from "./config.js?t=1798516750";
import {showZntDistribution} from "./znt.js?t=1798516750";
import {request,interruptible} from "./api.js?t=1798516750";

const dialog = byId("new-dialog");
const form = byId("new-form");
const difficulty = byId("difficulty");
const custom = byId("custom-settings");
const threshold = byId("eff-znt");
const exact = byId("eff-dom");
const progress = byId("eff-progress");
const sizes = {beginner: [9,9,10], intermediate: [16,16,40], expert: [16,30,99]};
const warnings = {beginner: 200, intermediate: 180, expert: 160};
const margins = {beginner: 1, intermediate: 1, expert: 9, custom: 1};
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
    const beginner = level === "beginner" || level === "custom" && byId("rows").valueAsNumber === 9 &&
        byId("cols").valueAsNumber === 9 && byId("mines").valueAsNumber === 10;
    const impossible = beginner && ratio && ratio.numerator > 3 * ratio.denominator;
    threshold.setCustomValidity(ratio === false ? tr("invalidEffInput") : impossible ? tr("beginnerLimit") : "");
    threshold.placeholder = warnings[level] ?? tr("noEffLimit");
    threshold.classList.toggle("eff-inactive", !ratio);
    byId("eff-znt-warning").hidden = !ratio || 100 * ratio.numerator / ratio.denominator <= (warnings[level] ?? 160);
    exact.disabled = !ratio;
}

function randomSeed() {
    return Array.from(crypto.getRandomValues(new Uint8Array(16)), byte => byte.toString(16).padStart(2, "0")).join("");
}

export function initNewGame(start, fail) {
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
        if (active) return;
        progress.textContent = "";
        updateForm();
        dialog.showModal();
    }
    byId("new-game").onclick = open;
    function cancel() {
        if (!active?.searching) return;
        active.searching = false;
        request("play/eff/stop").catch(fail);
        dialog.close();
    }
    dialog.onclose = () => {
        if (!dialog.open) cancel();
    };
    window.addEventListener("pagehide", cancel);
    window.addEventListener("hashchange", cancel);
    async function launch(options) {
        if (active) return;
        const {board, target, extraClicks} = options;
        const job = active = {searching: !!target};
        const controls = form.querySelectorAll("input, select, button:not([data-close])");
        for (const control of controls) control.disabled = true;
        try {
            if (target) {
                const update = data => {
                    if (job.searching && dialog.open)
                        progress.textContent = tr("effProgress", data.attempts, extraClicks ? data.domCalls : null);
                };
                await request("play/eff/start", {...board, seed: randomSeed(), target, extraClicks, threads: threadCount()});
                let attemptBudget = 1, nextUpdate = performance.now() + 100;
                while (job.searching && dialog.open) {
                    const before = performance.now();
                    const p = await request("play/eff/advance", interruptible ? {} : {attemptBudget}, update);
                    if (p.status === "Found") break;
                    if (interruptible || p.status !== "Searching") return;
                    // 无共享内存的 Worker 只能在批次间取消。按上一批耗时调节到约 16 ms，每秒最多刷新十次。
                    const now = performance.now();
                    attemptBudget = Math.min(2147483647, Math.max(1, Math.round(attemptBudget * 16 / Math.max(1, now - before))));
                    if (now >= nextUpdate) {
                        update(p);
                        nextUpdate = now + 100;
                    }
                }
                if (!job.searching || !dialog.open) return;
                job.searching = false;
            }
            await start(target ? "play/eff/accept" : "play/new", target ? {} : board);
            current = options;
            dialog.close();
        } catch (error) {
            progress.textContent = tr("requestFailed");
            fail(error);
        } finally {
            active = null;
            for (const control of controls) control.disabled = false;
            updateForm();
        }
    }
    form.onsubmit = event => {
        event.preventDefault();
        const level = difficulty.value;
        const [rows, cols, mines] = sizes[level] ?? ["rows","cols","mines"].map(id => byId(id).valueAsNumber);
        launch({board: {rows, cols, mines}, target: targetRatio(), extraClicks: exact.checked ? margins[level] : 0});
    };
    return {
        reset() { current = null; },
        async restart({rows, cols, mines}) {
            if (active) return;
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
