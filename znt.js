import {zntDistributions} from "./znt_data.js?t=1797996023";
import {locale, tr, numberText, formatCount} from "./i18n.js?t=1797996023";
import {setLocalizedText} from "./view.js?t=1797996023";
const zntDialog = document.getElementById("znt-dialog");
const zntDifficulty = document.getElementById("znt-difficulty");
const zntFrequency = document.getElementById("znt-frequency");
const zntAverage = document.getElementById("znt-average");
const zntHeatmap = document.getElementById("znt-heatmap");
const zntShowAverage = document.getElementById("znt-show-average");
const zntShowHeatmap = document.getElementById("znt-show-heatmap");
const zntChart = document.getElementById("znt-chart");
const zntSplit = document.getElementById("znt-split");
const zntXAxis = document.getElementById("znt-x-axis");
const zntZoomOut = document.getElementById("znt-zoom-out");
const zntZoomIn = document.getElementById("znt-zoom-in");
const zntCellDetails = document.getElementById("znt-cell-details");
const zntColors = [
    [68, 1, 84], [71, 44, 122], [59, 82, 139], [44, 113, 142], [33, 145, 140],
    [40, 174, 128], [94, 201, 98], [173, 220, 48], [253, 231, 37], [253, 145, 32], [226, 42, 32],
];

const zntTableData = {};
const zntHeatmapData = {};
const zntMaxZoom = 32;
const zntView = { zoom: 1, x: 0, y: 0 };
let zntDrag;
let zntFrame;
let zntSelectedCell;

let zntGameThreshold;
let zntTableNeedsRender;

// 以中级 ≥215% 的自然命中率为基准。分裂样本的产量不参与门槛选择。
const zntBandRate = zntDistributions.intermediate.natural.reduce((n, [d, b, c]) => n + (100 * b >= 215 * d ? c : 0), 0)
    / zntDistributions.intermediate.natural.reduce((n, [, , c]) => n + c, 0);

function zntBandKey(percent, { bandStart, tailStart }) {
    return percent >= bandStart ? Math.min(tailStart, Math.floor(percent)) : Math.round(percent * 10000) / 10000;
}

function sampleBandStart(natural, target) {
    const counts = [];
    for (const [clicks, bv, count] of natural) {
        const bin = Math.floor(100 * bv / clicks);
        counts[bin] = (counts[bin] ?? 0) + count;
    }
    // 选累计命中率最接近基准的整数门槛，连续空档取较低门槛。
    let distance = Infinity, cumulative = 0;
    for (let bin = counts.length - 1; bin >= 0; --bin) {
        cumulative += counts[bin] ?? 0;
        const delta = Math.abs(cumulative - target);
        if (delta > distance) return bin + 1;
        distance = delta;
    }
    return 0;
}

function buildZntTableData({ natural, estimates, exhaustive = false, tailStart = Infinity }) {
    const total = natural.reduce((sum, [, , count]) => sum + count, 0);
    const bandStart = exhaustive ? Infinity : sampleBandStart(natural, total * zntBandRate);

    const bands = new Map();
    let splitTotal = 0;
    for (const [clicks, bv, count] of natural) {
        const percent = zntBandKey(100 * bv / clicks, { bandStart, tailStart });
        if (!bands.has(percent)) bands.set(percent, { percent, count: 0, hits: 0 });
        bands.get(percent).count += count;
    }
    for (const [percent, tail, tailRse, bin, binRse, hits] of estimates) {
        const count = bands.get(percent)?.count ?? 0;
        bands.set(percent, { percent, count, hits, tail, tailRse, bin, binRse });
        splitTotal += hits;
    }

    const rows = [...bands.values()].sort((a, b) => b.percent - a.percent);
    let atOrAbove = 0;
    for (const row of rows) {
        atOrAbove += row.count;
        if (row.tail !== undefined) continue;
        row.tail = atOrAbove / total;
        row.bin = row.count / total;
        if (exhaustive) continue;
        // 自然样本每盘独立，累计和本档命中均按二项分布估算相对标准误。
        row.tailRse = Math.sqrt((1 - row.tail) / atOrAbove);
        row.binRse = Math.sqrt((1 - row.bin) / row.count);
    }
    return { rows, total, splitTotal, bandStart, tailStart };
}

function fillZntTable() {
    const level = zntDifficulty.value;
    const { exhaustive } = zntDistributions[level];
    const threshold = zntGameThreshold?.level === level ? zntGameThreshold.value : undefined;
    const distribution = zntTableData[level] ??= buildZntTableData(zntDistributions[level]);
    let rows = distribution.rows;
    let thresholdIndex = -1;
    if (threshold !== undefined) {
        const key = zntBandKey(threshold, distribution);
        const index = rows.findIndex(row => row.percent <= key);
        thresholdIndex = index < 0 ? rows.length : index;
        if (rows[thresholdIndex]?.percent !== key) {
            const tail = rows[thresholdIndex - 1]?.tail ?? 0;
            rows = rows.slice();
            rows.splice(thresholdIndex, 0, { percent: key, count: 0, hits: 0, tail, bin: 0 });
        }
    }

    const ratios = new Intl.NumberFormat(locale, { maximumFractionDigits: 4 });
    const odds = new Intl.NumberFormat(locale, { maximumFractionDigits: 1 });
    const percentages = new Intl.NumberFormat(locale, { style: "percent", maximumSignificantDigits: 4 });
    const counts = new Intl.NumberFormat(locale);
    const error = new Intl.NumberFormat(locale, { style: "percent", maximumFractionDigits: 1 });
    function showError(cell, value) {
        if (value === undefined) return;
        cell.dataset.error = tr("zntError") + " " + error.format(value);
        cell.tabIndex = 0;
        cell.setAttribute("aria-label", cell.textContent + " · " + cell.dataset.error);
    }
    const bandTable = document.getElementById("znt-bands");
    const bandBody = document.createDocumentFragment();
    const body = document.createDocumentFragment();
    for (const [index, { percent, count, hits, tail, tailRse, bin, binRse }] of rows.entries()) {
        const isThreshold = index === thresholdIndex;
        const row = document.createElement("tr");
        const grouped = percent >= distribution.bandStart;
        let label = ratios.format(percent);
        if (grouped) label = percent === distribution.tailStart ? "≥ " + percent : percent + "–" + (percent + 1);
        row.insertCell().textContent = label;
        const oneIn = 1 / tail;
        const oddsCell = row.insertCell();
        oddsCell.textContent = oneIn >= 1000 && Number.isFinite(oneIn)
            ? formatCount(oneIn, true) : odds.format(oneIn);
        // 先估算累计概率的 95% 区间，再反转两端得到筛选张数。概率下界为零时没有有限上界。
        if (grouped && tailRse >= .05) {
            const margin = 1.96 * tailRse;
            const low = formatCount(oneIn / (1 + margin), true);
            const high = margin < 1 ? formatCount(oneIn / (1 - margin), true) : "∞";
            oddsCell.textContent = low + " – " + high;
        }
        showError(oddsCell, tailRse);
        const frequency = row.insertCell();
        if (bin > 0 && bin < 1e-6) {
            const [mantissa, exponent] = (bin * 100).toExponential(3).split("e");
            frequency.textContent = Number(mantissa) + " × 10";
            const power = document.createElement("sup");
            power.textContent = exponent.replace("-", "−");
            frequency.append(power, "%");
        } else frequency.textContent = percentages.format(bin);
        showError(frequency, binRse);
        row.insertCell().textContent = exhaustive ? counts.format(count) : counts.format(count) + " / " + counts.format(hits);
        if (isThreshold) row.setAttribute("aria-current", "true");
        (grouped ? bandBody : body).append(row);
    }
    bandTable.hidden = !bandBody.childElementCount;
    bandTable.tBodies[0].replaceChildren(bandBody);
    zntFrequency.replaceChildren(body);
    const size = document.getElementById("znt-sample-size");
    size.nextElementSibling.hidden = !!exhaustive;
    setLocalizedText(size, exhaustive ? "zntExhaustive" : "zntSampleSize", distribution.total, distribution.splitTotal);
    setLocalizedText(zntFrequency.closest("table").tHead.rows[0].cells[3], exhaustive ? "zntLayoutCount" : "zntBothHits");

    const scroll = zntFrequency.closest(".znt-table-scroll");
    scroll.scrollTop = 0;
    if (thresholdIndex >= 0) {
        const row = scroll.querySelector("tr[aria-current]").getBoundingClientRect();
        scroll.scrollTop = row.top - scroll.getBoundingClientRect().top - (scroll.clientHeight - row.height) / 2;
    }
}

function zntBin(clicks, bv, useZnt) {
    return useZnt ? Math.floor(100 * bv / clicks) : clicks;
}

function buildZntHeatmapData({ natural: samples, weighted }, useZnt, split) {
    if (split) {
        // 高分段以分裂估计替换自然样本，原始命中数只在查看详情时使用。
        const natural = new Map();
        for (const [clicks, bv, count] of samples)
            if (100 * bv >= 210 * clicks) natural.set(clicks + ":" + bv, count);
        samples = samples.filter(([clicks, bv]) => 100 * bv < 210 * clicks);
        for (const [clicks, bv, count, hits] of weighted)
            samples.push([clicks, bv, count, hits, natural.get(clicks + ":" + bv) ?? 0]);
    }
    let minX = Infinity, maxX = 0, minBv = Infinity, maxBv = 0, maxCount = 0;
    const cells = new Map();
    for (const [clicks, bv, count] of samples) {
        const bin = zntBin(clicks, bv, useZnt);
        const key = bin + ":" + bv;
        let cell = cells.get(key);
        if (cell) cell.count += count;
        else {
            cell = { bin, bv, count };
            cells.set(key, cell);
        }
        minX = Math.min(minX, bin);
        maxX = Math.max(maxX, bin);
        minBv = Math.min(minBv, bv);
        maxBv = Math.max(maxBv, bv);
        maxCount = Math.max(maxCount, cell.count);
    }

    const orderedCells = Array.from(cells.values()).sort((a, b) => a.bv - b.bv || a.bin - b.bin);
    const minCount = orderedCells.reduce((min, cell) => Math.min(min, cell.count), 1);
    const logMin = Math.log(minCount), logSpan = Math.log(maxCount) - logMin;
    const rectangles = orderedCells.map(({ bin, bv, count }, i) => {
        const previous = orderedCells[i - 1], next = orderedCells[i + 1];
        // 同一行的相邻色块延伸到档位中心的中点，首尾保留原来的外边界。
        const startX = previous?.bv === bv ? (previous.bin + bin + 1) / 2 : bin;
        const endX = next?.bv === bv ? (bin + next.bin + 1) / 2 : bin + 1;
        const position = (Math.log(count) - logMin) / logSpan * (zntColors.length - 1);
        const lower = Math.min(zntColors.length - 2, Math.floor(position));
        const weight = position - lower;
        const channels = zntColors[lower].map((value, i) => Math.round(value + weight * (zntColors[lower + 1][i] - value)));
        return { bin, bv, startX, endX, color: "rgb(" + channels.join(",") + ")" };
    });
    return { minX, maxX, minBv, maxBv, minCount, maxCount, rectangles, samples, split };
}

function getZntHeatmapData() {
    const level = zntDifficulty.value, axis = zntXAxis.value;
    const split = zntSplit.checked && !zntSplit.disabled;
    const key = level + ":" + axis + ":" + split;
    return zntHeatmapData[key] ??= buildZntHeatmapData(zntDistributions[level], axis === "znt", split);
}

function zntPlotBounds() {
    return { left: 43, top: 9, right: zntChart.clientWidth - 15, bottom: zntChart.clientHeight - 44 };
}

function zntProjection(data, bounds) {
    const fullWidth = data.maxX - data.minX + 1, fullHeight = data.maxBv - data.minBv + 1;
    const leftBin = data.minX + zntView.x * fullWidth;
    const topBv = data.maxBv - zntView.y * fullHeight;
    const width = fullWidth / zntView.zoom, height = fullHeight / zntView.zoom;
    const dx = (bounds.right - bounds.left) / width, dy = (bounds.bottom - bounds.top) / height;
    const ratio = window.devicePixelRatio;
    return {
        leftBin, topBv, width, height, dy, ratio,
        x: bin => bounds.left + (bin - leftBin) * dx,
        y: bv => bounds.top + (topBv - bv) * dy,
        pixel: value => Math.round(value * ratio) / ratio,
    };
}

function drawZntHeatmap() {
    const useZnt = zntXAxis.value === "znt";
    const data = getZntHeatmapData();
    const { minX, maxX, minBv, maxBv, maxCount, rectangles } = data;
    const bounds = zntPlotBounds();
    const { left, top, right, bottom } = bounds;
    const view = zntProjection(data, bounds);
    const { x, y, pixel, dy, ratio } = view;
    const width = zntChart.clientWidth, height = zntChart.clientHeight;
    zntChart.width = Math.round(width * ratio);
    zntChart.height = Math.round(height * ratio);
    const ctx = zntChart.getContext("2d");
    ctx.scale(ratio, ratio);

    ctx.fillStyle = "#f6f8fc";
    ctx.fillRect(left, top, right - left, bottom - top);
    let outline;
    for (const cell of rectangles) {
        const { bv, startX, endX, color } = cell;
        const cellLeft = Math.max(left, pixel(x(startX))), cellRight = Math.min(right, pixel(x(endX)));
        const cellTop = Math.max(top, pixel(y(bv))), cellBottom = Math.min(bottom, pixel(y(bv - 1)));
        if (cellRight <= cellLeft || cellBottom <= cellTop) continue;
        const cellWidth = cellRight - cellLeft, cellHeight = cellBottom - cellTop;
        ctx.fillStyle = color;
        ctx.fillRect(cellLeft, cellTop, cellWidth, cellHeight);
        if (cell === zntSelectedCell) outline = [cellLeft, cellTop, cellWidth, cellHeight];
    }
    if (outline) {
        ctx.save();
        ctx.beginPath();
        ctx.rect(left, top, right - left, bottom - top);
        ctx.clip();
        ctx.strokeStyle = "#fff";
        ctx.lineWidth = 3;
        ctx.strokeRect(...outline);
        ctx.strokeStyle = "#172033";
        ctx.lineWidth = 1;
        ctx.strokeRect(...outline);
        ctx.restore();
    }

    ctx.strokeStyle = "#9aa8bf";
    ctx.strokeRect(left, top, right - left, bottom - top);
    ctx.fillStyle = "#43536c";
    ctx.font = '12px "Segoe UI", "Microsoft YaHei UI", sans-serif';
    ctx.textAlign = "center";
    ctx.textBaseline = "top";
    const spanX = maxX - minX;
    const baseTickX = useZnt ? (spanX > 160 || width < 410 ? 40 : 20) : (spanX > 60 ? 20 : 10);
    const tickX = Math.max(1, Math.round(baseTickX / zntView.zoom));
    const rightBin = Math.min(maxX, view.leftBin + view.width);
    for (let bin = Math.ceil(view.leftBin / tickX) * tickX; bin <= rightBin; bin += tickX)
        ctx.fillText(useZnt ? bin + "%" : bin, x(bin), bottom + 6);
    ctx.fillText(useZnt ? "ZNT (3BV / DOM)" : "CLS", (left + right) / 2, height - 16);

    ctx.textAlign = "right";
    ctx.textBaseline = "middle";
    const tickY = Math.max(1, Math.round((maxBv - minBv > 100 ? 20 : 10) / zntView.zoom));
    const bottomBv = Math.max(minBv, view.topBv - view.height + 0.5);
    const topBv = Math.min(maxBv, view.topBv + 0.5);
    for (let bv = Math.ceil(bottomBv / tickY) * tickY; bv <= topBv; bv += tickY)
        ctx.fillText(bv, left - 6, y(bv) + dy / 2);
    ctx.translate(8, (top + bottom) / 2);
    ctx.rotate(-Math.PI / 2);
    ctx.textAlign = "center";
    ctx.fillText("3BV", 0, 0);
    const scale = zntDistributions[zntDifficulty.value].exhaustive ? "zntExhaustiveScale" :
        data.split ? "zntWeightedScale" : "zntLogCount";
    setLocalizedText(document.getElementById("znt-count-scale"), scale);
    document.getElementById("znt-min-count").textContent = data.minCount < 1 ? data.minCount.toExponential(2) : "1";
    document.getElementById("znt-max-count").textContent = numberText(maxCount);
    zntZoomOut.disabled = zntView.zoom === 1;
    zntZoomIn.disabled = zntView.zoom === zntMaxZoom;
}

function scheduleZntHeatmap() {
    if (!zntDialog.open || zntHeatmap.hidden) return;
    zntFrame ??= requestAnimationFrame(() => {
        zntFrame = undefined;
        if (zntDialog.open && !zntHeatmap.hidden) drawZntHeatmap();
    });
}

function setZntView(zoom, x, y) {
    const limit = 1 - 1 / zoom;
    zntView.zoom = zoom;
    zntView.x = Math.max(0, Math.min(limit, x));
    zntView.y = Math.max(0, Math.min(limit, y));
}

function resetZntView() {
    setZntView(1, 0, 0);
    zntSelectedCell = undefined;
    zntCellDetails.textContent = "";
}

function zoomZntHeatmap(factor, x, y) {
    const zoom = Math.min(zntMaxZoom, Math.max(1, zntView.zoom * factor));
    if (zoom === zntView.zoom) return;
    // 让缩放前后光标下的数据坐标相同。
    const change = 1 / zntView.zoom - 1 / zoom;
    setZntView(zoom, zntView.x + x * change, zntView.y + y * change);
    scheduleZntHeatmap();
}

function zntPointerInPlot(event, { left, top, right, bottom } = zntPlotBounds()) {
    const canvas = zntChart.getBoundingClientRect();
    const x = event.clientX - canvas.left, y = event.clientY - canvas.top;
    return x >= left && x < right && y >= top && y < bottom ? { x, y } : undefined;
}

function showZntCell(event) {
    const bounds = zntPlotBounds();
    const point = zntPointerInPlot(event, bounds);
    if (!point) return;
    const data = getZntHeatmapData();
    const { x, y, pixel } = zntProjection(data, bounds);
    zntSelectedCell = data.rectangles.find(({ bv, startX, endX }) =>
        pixel(y(bv)) <= point.y && point.y < pixel(y(bv - 1)) &&
        pixel(x(startX)) <= point.x && point.x < pixel(x(endX)));
    if (zntSelectedCell) {
        const { bin, bv } = zntSelectedCell;
        const useZnt = zntXAxis.value === "znt";
        zntCellDetails.textContent = data.samples
            .filter(([clicks, rowBv]) => rowBv === bv && zntBin(clicks, rowBv, useZnt) === bin)
            .map(([clicks, , count, hits, observed]) => {
                const label = "BV " + numberText(bv) + " · DOM " + numberText(clicks);
                if (hits === undefined) return label + " · COUNT " + numberText(count);
                const equivalent = count < 0.001 ? count.toExponential(3) : numberText(count, { maximumSignificantDigits: 4 });
                return label + " · " + tr("zntBothHits") + " " + numberText(observed) + " / " + numberText(hits)
                    + " · " + tr("zntEquivalent") + " " + equivalent;
            })
            .join("\n");
    } else {
        zntCellDetails.textContent = "";
    }
    drawZntHeatmap();
}

function updateZntPage() {
    const { exhaustive, weighted } = zntDistributions[zntDifficulty.value];
    zntSplit.closest("label").hidden = !!exhaustive;
    zntSplit.disabled = !weighted.length;
    if (zntSplit.disabled) zntSplit.checked = false;
    if (!zntHeatmap.hidden) {
        drawZntHeatmap();
    } else if (zntTableNeedsRender) {
        fillZntTable();
        zntTableNeedsRender = false;
    }
}

function showZntPage(heatmap) {
    zntAverage.hidden = heatmap;
    zntHeatmap.hidden = !heatmap;
    zntShowAverage.setAttribute("aria-pressed", String(!heatmap));
    zntShowHeatmap.setAttribute("aria-pressed", String(heatmap));
    updateZntPage();
}

function showZntDistribution(level, threshold) {
    zntDifficulty.value = level;
    zntGameThreshold = threshold === undefined ? undefined : { level, value: threshold };
    zntTableNeedsRender = true;
    resetZntView();
    zntDialog.showModal();
    showZntPage(false);
}

function refreshZntHeatmap() {
    resetZntView();
    drawZntHeatmap();
}

zntXAxis.addEventListener("change", refreshZntHeatmap);
zntSplit.addEventListener("change", refreshZntHeatmap);
zntDifficulty.addEventListener("change", () => {
    zntTableNeedsRender = true;
    resetZntView();
    updateZntPage();
});

zntZoomIn.addEventListener("click", () => zoomZntHeatmap(1.5, 0.5, 0.5));
zntZoomOut.addEventListener("click", () => zoomZntHeatmap(1 / 1.5, 0.5, 0.5));
zntChart.addEventListener("wheel", event => {
    const bounds = zntPlotBounds();
    const point = zntPointerInPlot(event, bounds);
    if (!point) return;
    event.preventDefault();
    const unit = event.deltaMode === 1 ? 16 : event.deltaMode === 2 ? zntChart.clientHeight : 1;
    const x = (point.x - bounds.left) / (bounds.right - bounds.left);
    const y = (point.y - bounds.top) / (bounds.bottom - bounds.top);
    zoomZntHeatmap(Math.exp(-event.deltaY * unit * 0.0025), x, y);
}, { passive: false });

zntChart.addEventListener("pointerdown", event => {
    if (!event.isPrimary || event.button !== 0 || !zntPointerInPlot(event)) return;
    zntDrag = {
        id: event.pointerId, clientX: event.clientX, clientY: event.clientY,
        startX: zntView.x, startY: zntView.y, moved: false,
    };
    zntChart.setPointerCapture(event.pointerId);
});
zntChart.addEventListener("pointermove", event => {
    if (zntDrag?.id !== event.pointerId) return;
    const dx = event.clientX - zntDrag.clientX, dy = event.clientY - zntDrag.clientY;
    if (!zntDrag.moved && Math.hypot(dx, dy) < 4) return;
    zntDrag.moved = true;
    if (zntView.zoom === 1) return;
    const { left, top, right, bottom } = zntPlotBounds();
    setZntView(zntView.zoom, zntDrag.startX - dx / ((right - left) * zntView.zoom),
        zntDrag.startY - dy / ((bottom - top) * zntView.zoom));
    scheduleZntHeatmap();
});
zntChart.addEventListener("pointerup", event => {
    if (zntDrag?.id !== event.pointerId) return;
    if (!zntDrag.moved) showZntCell(event);
    zntDrag = undefined;
});
zntChart.addEventListener("lostpointercapture", event => {
    if (zntDrag?.id === event.pointerId) zntDrag = undefined;
});

document.querySelector(".znt-gradient").style.backgroundImage =
    "linear-gradient(to right, " + zntColors.map(channels => "rgb(" + channels.join(",") + ")").join(",") + ")";
zntShowAverage.addEventListener("click", () => showZntPage(false));
zntShowHeatmap.addEventListener("click", () => showZntPage(true));
window.addEventListener("resize", scheduleZntHeatmap);

export {showZntDistribution};
