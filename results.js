function renderAnalysisButton() {
    const { controller, result } = search;
    const starting = controller && result?.engine === undefined;
    const running = controller && !starting && !result.finished && !result.limitReached;
    analysisButton.disabled = (operationBusy && !thrpController) || starting || (mode === "play" && (playState.lost || playState.won));
    analysisButton.dataset.i18n = thrpController ? "stopThrP" : running ? result.paused ? "resumeSearch" : "pauseSearch" : "startAnalysis";
    analysisButton.textContent = tr(analysisButton.dataset.i18n);
}

function renderSearchPanel() {
    renderAnalysisButton();
    renderAnalysisResult();
    renderDetail();
}

function formatCount(value, compact = false) {
    const scientific = typeof value === "string" && value.includes("e") ? value : Number(value).toExponential(6);
    const [mantissa, exponentText] = scientific.split("e");
    const exponent = Number(exponentText);
    if (exponent >= (compact ? 21 : 15))
        return scientific;
    const unit = Math.max(0, Math.floor(exponent / 3));
    const digits = (Number(mantissa) * 10 ** (exponent - unit * 3)).toPrecision(compact ? 4 : 7);
    return (compact || unit <= 1 ? Number(digits).toString() : digits) + ["", "K", "M", "B", "T", "Qa", "Qi"][unit];
}

function formatPercent(value) {
    const percent = Number(value) * 100;
    return `${percent > 0 && percent < 0.0001 ? percent.toExponential(3) : percent.toFixed(4)}%`;
}

function formatWeightedScore(score, compact = false) {
    if (!Number.isFinite(score) || score <= 0) return "—";
    const value = Math.log2(score);
    return compact ? value.toFixed(1) : numberText(value, { maximumSignificantDigits: 8, signDisplay: "exceptZero" });
}

function renderAnalysisResult() {
    const result = search.result;
    let status = "";
    if (result?.finished) status = result.engine === SearchEngine.BruteForce ? "exactComplete" : "searchComplete";
    else if (result?.limitReached) status = "nodeLimitReached";
    else if (result?.paused) status = "searchPaused";
    else if (search.controller) status = result ? "searching" : "startingSearch";
    byId("analysis-summary").hidden = !status;
    updateText(byId("search-status"), status ? tr(status) : "");
    updateText(byId("search-count"), result?.nodes > 0 ? tr("nodeCount", formatCount(result.nodes)) : "");
    renderSearchSpeed();
    updateText(byId("search-depth"), result?.completedDepth > 0 ? tr("completedDepth", result.completedDepth) : "");
    renderLayoutCount();
}

function renderSearchSpeed() {
    const { result, controller } = search;
    const speed = controller && result && !result.paused && !result.finished && !result.limitReached ? search.speed() : 0;
    updateText(byId("search-speed"), speed > 0 ? tr("nodeSpeed", formatCount(Math.round(speed))) : "");
}

function renderLayoutCount() {
    const hasThrPDetails = thrpResult && hasDistribution(thrpResult);
    const count = hasThrPDetails ? thrpResult.candidateCount : candidateCount;
    byId("board-count-row").hidden = !count && !probabilityPending;
    updateText(byId("board-count"), count ? (hasThrPDetails ? Number(count).toLocaleString(locale) : formatCount(count)) : "");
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

const detailLabels = {
    [SearchEngine.Safe]: ["guaranteedSafe", "safeChance"],
    [SearchEngine.Anytime]: ["anytime", "currentScore"],
    [SearchEngine.BruteForce]: ["exactEnumeration", "exactWinRate"]
};

function renderDetail() {
    const cell = cellDetail.cell;
    cellDetail.panel.hidden = cell < 0;
    if (cellDetail.panel.hidden) return;
    const state = activeState();
    const candidate = !thrpResult && search.result ? candidateView.selected : null;
    const move = candidate?.cell === cell ? candidate : null;
    const { data: detailData, parts } = cellDetail;
    updateText(parts.position, cellPosition(cell, state));
    parts.status.hidden = !parts.status.textContent;
    parts.content.hidden = !detailData;
    if (detailData) updateText(parts.risk, formatPercent(detailData.probability));
    const risk = detailData?.longTermRisk;
    parts["long-term-risk"].hidden = !risk;
    if (risk) {
        const bodyProbability = parts["risk-body-union"];
        updateText(bodyProbability, formatPercent(risk.bodyUnion));
        bodyProbability.parentElement.hidden = Number(risk.bodyUnion) === 0;
        const distribution = parts["risk-restriction-distribution"];
        const counts = risk.restrictionCounts;
        let index = 0;
        for (let k = 0; k < counts.length; ++k) {
            if (Number(counts[k]) === 0) continue;
            const row = distribution.children[index++] ?? distribution.appendChild(document.createElement("div"));
            updateText(row, tr("restrictionsHit", k, formatPercent(counts[k])));
        }
        while (distribution.childElementCount > index) distribution.lastElementChild.remove();
        distribution.previousElementSibling.hidden = distribution.childElementCount === 0;
    }
    const engine = search.result?.engine;
    parts["score-row"].hidden = !move;
    updateText(parts.engine, move ? tr(engine === SearchEngine.BruteForce ? "endgameBruteforce" : detailLabels[engine][0]) : "");
    if (move) {
        updateText(parts["score-label"], tr(detailLabels[engine][1]));
        const score = move.value;
        updateText(parts.score, score === null ? "—" : formatPercent(score));
    }
    const anytimeMove = engine === SearchEngine.Anytime ? move : undefined;
    renderObserve(parts["observe-result"], parts["observe-score-heading"], detailData?.observe, anytimeMove?.branches ?? []);
    const history = anytimeMove?.history ?? [];
    const searchHistory = parts["anytime-search-history"];
    searchHistory.hidden = parts.side.hidden = history.length === 0;
    parts.columns.classList.toggle("split", !parts.side.hidden);
    renderTableRows(searchHistory, history, 2, (row, { depth, value }, index) => {
        updateText(row.cells[0], String(depth));
        updateText(row.cells[1], formatPercent(value));
        row.classList.toggle("latest", index === history.length - 1);
    });
}

const thrpDetailsButton = byId("thrp-calculate-details");
const thrpResultDetails = byId("thrp-result-details");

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

function hasDistribution(result) {
    return result.engine !== ThrPEngine.JavaSafeEff && result.engine !== ThrPEngine.NN &&
        result.status !== ThrPStatus.ProofOnly && result.status !== ThrPStatus.TooManyLayouts;
}

// 一个求解结果中的各候选分布固定。重复刷新时保留柱状图及其文本选区。
let chartSource;
function renderThrPResult() {
    const result = thrpResult;
    const visible = result && result.engine !== ThrPEngine.JavaSafeEff && result.engine !== ThrPEngine.NN;
    thrpResultPanel.hidden = !visible;
    if (!visible) {
        chartSource = null;
        return;
    }
    const detailed = hasDistribution(result);
    thrpResultDetails.hidden = !detailed;
    thrpDetailsButton.hidden = detailed;
    if (!detailed) {
        chartSource = null;
        return;
    }
    const entry = candidateView.selected;
    if (chartSource?.result === result && chartSource.entry === entry && chartSource.locale === locale) return;
    drawDistribution(result, entry);
    chartSource = { result, entry, locale };
}

function drawDistribution(result, entry) {
    const { completedLayouts, wins } = entry ?? result;
    const buckets = (entry?.distribution ?? result.winningThrP).slice();
    if (!Number.isInteger(completedLayouts) || buckets.some(bucket => bucket.length !== 5 || !Array.isArray(bucket[2]))) {
        clearThrPResult();
        throw new UiError("outdatedWasm");
    }
    const percent = value => numberText(value, { style: "percent", maximumFractionDigits: 2 });
    const formatRate = count => `${numberText(count)}(${percent(count / result.candidateCount)})`;
    updateText(byId("thrp-wins"), `${formatRate(wins)}\u00a0/\u00a0${formatRate(result.rootEligible)}`);
    const completed = byId("thrp-completed-layouts");
    const allLayoutsSearched = completedLayouts === result.rootEligible;
    updateText(completed, `${numberText(completedLayouts)}\u00a0/\u00a0${numberText(result.rootEligible)}`);
    completed.parentElement.hidden = allLayoutsSearched;
    byId("thrp-unsearched-legend").hidden = allLayoutsSearched;
    const figure = byId("thrp-distribution");
    setLocalizedText(figure.querySelector("figcaption"), result.minThrPPercent ? "thrpDistribution" : "thrpAllDistribution", result.minThrPPercent);
    const discardedLabel = result.minThrPPercent ? "thrpDiscarded" : "thrpLost";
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
