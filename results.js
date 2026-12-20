import {byId, textElement, updateText, setLocalizedText} from "./view.js?t=1797765273";
import {tr, locale, numberText} from "./i18n.js?t=1797765273";
import {cellCoordinate} from "./board.js?t=1797765273";

function formatPercent(value) {
    const percent = Number(value) * 100;
    return `${percent > 0 && percent < 0.0001 ? percent.toExponential(3) : percent.toFixed(4)}%`;
}

function formatWeightedScore(score, compact = false) {
    if (!Number.isFinite(score) || score <= 0) return "—";
    const value = Math.log2(score);
    return compact ? value.toFixed(1) : numberText(value, { maximumSignificantDigits: 8, signDisplay: "exceptZero" });
}

function renderTableRows(table, rows, columns, renderRow) {
    const body = table.tBodies[0];
    rows.forEach((value, index) => {
        const row = body.rows[index] ?? body.insertRow();
        while (row.cells.length < columns) row.insertCell();
        renderRow(row, value, index);
    });
    while (body.rows.length > rows.length) body.deleteRow(rows.length);
}

function renderObserve(observeResult, heading, observation, branches) {
    observeResult.hidden = !observation;
    if (!observation) return;
    const hasScores = branches.length > 0;
    heading.hidden = !hasScores;
    const digits = [...observation.keys()].filter(digit => Number(observation[digit]) !== 0);
    renderTableRows(observeResult, digits, 3, (row, digit) => {
        updateText(row.cells[0], digit === 9 ? tr("mineHit") : tr("numberOutcome", digit));
        updateText(row.cells[1], formatPercent(observation[digit]));
        row.cells[2].hidden = !hasScores;
        if (hasScores) {
            const branch = branches.find((item) => item.digit === digit);
            updateText(row.cells[2], digit === 9 ? "0%" : branch ? formatPercent(branch.value) : "—");
        }
    });
}

const thrpBars = document.querySelector("#thrp-distribution ul");

function fitThrPLabels() {
    const count = thrpBars.children.length;
    const width = thrpBars.clientWidth;
    if (!count || !width) return;
    const maxLabels = Math.max(2, Math.floor(width / 64));
    const dense = count > maxLabels;
    thrpBars.classList.toggle("thrp-dense", dense);
    const labels = [];
    for (let i = 0; i < count; ++i) {
        const label = thrpBars.children[i].lastElementChild;
        label.hidden = dense && i !== Math.round(labels.length * (count - 1) / (maxLabels - 1));
        if (!label.hidden) labels.push(label);
    }
    const bounds = labels.map(label => label.getBoundingClientRect());
    let right = -Infinity;
    bounds.forEach((rect, index) => {
        if (rect.left < right + 4) labels[index].hidden = true;
        else right = rect.right;
    });
}

window.addEventListener("resize", fitThrPLabels);

export function isProbabilityScore(scoring) {
    return scoring === "ThrP" || scoring === "ZiniMatch";
}

export function distribution(result, entry) {
    const minimum = result.minThrPPercent;
    const match = result.scoring === "ZiniMatch";
    const buckets = entry.distribution.map(({ratio,won,discarded,unsearched}) =>
        [ratio.numerator,ratio.denominator,won,discarded,unsearched]);
    const {completed:completedLayouts, won:wins} = entry;
    const percent = value => numberText(value, { style: "percent", maximumFractionDigits: 2 });
    const formatRate = count => `${numberText(count)}(${percent(count / result.totalLayouts)})`;
    updateText(byId("thrp-wins"), `${formatRate(wins)}\u00a0/\u00a0${formatRate(Number(result.eligibleLayouts))}`);
    const completed = byId("thrp-completed-layouts");
    const allLayoutsSearched = completedLayouts === Number(result.eligibleLayouts);
    updateText(completed, `${numberText(completedLayouts)}\u00a0/\u00a0${numberText(Number(result.eligibleLayouts))}`);
    completed.parentElement.hidden = allLayoutsSearched;
    byId("thrp-unsearched-legend").hidden = allLayoutsSearched;
    const figure = byId("thrp-distribution");
    setLocalizedText(figure.querySelector("figcaption"), match ? "thrpMatchDistribution" : minimum ? "thrpDistribution" : "thrpAllDistribution", minimum);
    const discardedLabel = minimum || match ? "thrpDiscarded" : "thrpLost";
    setLocalizedText(document.querySelector(".thrp-discarded[data-i18n]"), discardedLabel);
    const maxExtra = Math.max(0, ...buckets.map(([, , wins]) => wins.length - 1));
    byId("thrp-extra-legend").hidden = maxExtra === 0;
    if (buckets.length) {
        const clickColors = Array.from({ length: maxExtra + 1 }, (_, extra) =>
            `color-mix(in hsl, var(--thrp-won-color), var(--thrp-extra-color) ${100 * extra / Math.max(1, maxExtra)}%)`);
        const chips = clickColors.slice(1).map((color, index) => {
            const chip = textElement("span", numberText(index + 1), "thrp-extra-chip");
            chip.style.setProperty("--thrp-color", color);
            return chip;
        });
        byId("thrp-extra-colors").replaceChildren(...chips);
        buckets.sort(([a, b], [c, d]) => a / b - c / d);
        const totals = buckets.map(([, , wins, discarded, unsearched]) => wins.reduce((sum, count) => sum + count, discarded + unsearched));
        const maxCount = Math.max(...totals);
        const axisMax = 10 ** Math.ceil(Math.log10(maxCount));
        const height = count => 100 * Math.log1p(count) / Math.log1p(axisMax);
        const axis = figure.querySelector(".thrp-y-axis");
        const ticks = document.createDocumentFragment();
        const maxLabel = axisMax.toLocaleString(locale);
        axis.style.minWidth = `${maxLabel.length + 1}ch`;
        for (let count = 0; count <= axisMax; count = count ? count * 10 : 1) {
            const tick = textElement("span", numberText(count));
            tick.style.top = `${100 - height(count)}%`;
            ticks.append(tick);
        }
        axis.replaceChildren(ticks);

        const rows = document.createDocumentFragment();
        for (const [index, [numerator, denominator, wins, discarded, unsearched]] of buckets.entries()) {
            const label = textElement("span", percent(numerator / denominator));
            const track = document.createElement("div");
            track.className = "thrp-bar-track";
            const total = totals[index];
            track.style.setProperty("--thrp-bar-height", `${height(total)}%`);
            const stack = document.createElement("div");
            stack.className = "thrp-bar-stack";
            const segments = [
                ...wins.map((count, extra) => [count, extra ? tr("thrpExtraClicks", extra) : tr("thrpFeasible"), clickColors[extra]]),
                [discarded, tr(discardedLabel), "var(--thrp-discarded-color)"],
                [unsearched, tr("thrpUnsearched"), "var(--thrp-unsearched-color)"]
            ];
            const details = [];
            for (const [count, description, color] of segments) {
                if (!count) continue;
                const bar = document.createElement("span");
                bar.className = "thrp-bar";
                bar.style.setProperty("--thrp-color", color);
                bar.style.flexGrow = count;
                details.push(`${description} · ${numberText(count)}`);
                stack.append(bar);
            }
            const value = textElement("span", numberText(total), "thrp-bar-value");
            track.append(stack, value);
            const row = document.createElement("li");
            row.title = [tr("thrpBar", label.textContent, value.textContent), ...details].join("\n");
            row.setAttribute("aria-label", row.title);
            row.append(track, label);
            rows.append(row);
        }
        thrpBars.replaceChildren(rows);
    }
    figure.hidden = !buckets.length;
    if (buckets.length) fitThrPLabels();
}

const parts = Object.fromEntries([...byId("cell-detail").querySelectorAll("[data-detail]")].map(node => [node.dataset.detail,node]));

export function renderDetail(board, data, result) {
    byId("cell-detail").hidden = !data;
    if (!data) return;
    const move = result?.moves.find(m => m.cell === data.cell);
    updateText(parts.position, tr("cellPosition",cellCoordinate(data.cell,board)));
    parts.content.hidden = false;
    updateText(parts.risk,formatPercent(data.mineProbability));
    updateText(parts.engine, move ? result.engine : "");
    parts["score-row"].hidden = !move;
    if (move) {
        updateText(parts["score-label"],tr(move.safety !== undefined ? "safeChance" : "score"));
        updateText(parts.score, formatPercent(move.value ?? move.safety ?? (result.engine === "Safe" ? 1 : move.wins/result.layouts)));
    }
    renderObserve(parts["observe-result"],parts["observe-score-heading"],data.outcomes,move?.outcomes ?? []);
    const history = move?.history ?? [];
    const searchHistory = parts["anytime-search-history"];
    searchHistory.hidden = parts.side.hidden = history.length === 0;
    parts.columns.classList.toggle("split", !parts.side.hidden);
    renderTableRows(searchHistory, history, 2, (row, { depth, value }, index) => {
        updateText(row.cells[0], String(depth));
        updateText(row.cells[1], formatPercent(value));
        row.classList.toggle("latest", index === history.length - 1);
    });
    const risk = data.risk;
    parts["long-term-risk"].hidden = !risk;
    if (risk) {
        updateText(parts["risk-body-union"],formatPercent(risk.body));
        const rows = [textElement("div",tr("compensation")+" "+formatPercent(risk.compensation))];
        risk.restrictions.forEach((p,i) => {
            if (p) rows.push(textElement("div",tr("restrictionsHit",i,formatPercent(p))));
        });
        parts["risk-restriction-distribution"].replaceChildren(...rows);
    }
}
export {formatPercent,formatWeightedScore};
