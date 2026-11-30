const zntDialog = document.getElementById("znt-dialog");
const zntDifficulty = document.getElementById("znt-difficulty");
const zntFrequency = document.getElementById("znt-frequency");
const zntAverage = document.getElementById("znt-average");
const zntHeatmap = document.getElementById("znt-heatmap");
const zntShowAverage = document.getElementById("znt-show-average");
const zntShowHeatmap = document.getElementById("znt-show-heatmap");
const zntChart = document.getElementById("znt-chart");
const zntXAxis = document.getElementById("znt-x-axis");
const zntZoomOut = document.getElementById("znt-zoom-out");
const zntZoomIn = document.getElementById("znt-zoom-in");
const zntCellDetails = document.getElementById("znt-cell-details");
const zntColors = [
    [68, 1, 84], [71, 44, 122], [59, 82, 139], [44, 113, 142], [33, 145, 140],
    [40, 174, 128], [94, 201, 98], [173, 220, 48], [253, 231, 37],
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
const zntCompactNumberOptions = { notation: "compact", maximumSignificantDigits: 4 };

function buildZntTableData(samples) {
    const frequencies = new Map();
    for (const [clicks, bv, count] of samples) {
        // 三档盘面的点击数最多为 381。不同 ZNT 的间距至少为 100 / 381² 个百分点，足以用 Number 区分。
        const percent = 100 * bv / clicks;
        frequencies.set(percent, (frequencies.get(percent) ?? 0) + count);
    }

    const sorted = [...frequencies].sort(([a], [b]) => b - a);
    let atOrAbove = 0;
    const rows = sorted.map(([percent, count]) => {
        atOrAbove += count;
        return { percent, count, atOrAbove };
    });
    return { rows, total: atOrAbove };
}

function fillZntTable() {
    const level = zntDifficulty.value;
    const threshold = zntGameThreshold?.level === level ? zntGameThreshold.value : undefined;
    const distribution = zntTableData[level] ??= buildZntTableData(zntCounts[level]);
    const { total } = distribution;
    let rows = distribution.rows;
    let thresholdIndex = -1;
    if (threshold !== undefined) {
        const index = rows.findIndex(({ percent }) => percent <= threshold);
        thresholdIndex = index === -1 ? rows.length : index;
        if (rows[thresholdIndex]?.percent !== threshold) {
            // 插入的门槛行沿用上一行的累计达标数。位于表顶时达标数为 0。
            const atOrAbove = rows[thresholdIndex - 1]?.atOrAbove ?? 0;
            rows = rows.slice();
            rows.splice(thresholdIndex, 0, { percent: threshold, count: 0, atOrAbove });
        }
    }

    const ratios = new Intl.NumberFormat(locale, { maximumFractionDigits: 4 });
    const odds = new Intl.NumberFormat(locale, { maximumFractionDigits: 1 });
    const compactOdds = new Intl.NumberFormat(locale, zntCompactNumberOptions);
    const percentages = new Intl.NumberFormat(locale, { style: "percent", maximumSignificantDigits: 4 });
    const counts = new Intl.NumberFormat(locale);
    const body = document.createDocumentFragment();
    for (const [index, { percent, count, atOrAbove }] of rows.entries()) {
        const isThreshold = index === thresholdIndex;
        const row = document.createElement("tr");
        row.insertCell().textContent = isThreshold
            ? numberText(percent, { maximumFractionDigits: 20 })
            : ratios.format(percent);
        const oneIn = atOrAbove ? total / atOrAbove : Infinity;
        row.insertCell().textContent = (oneIn >= 1000 ? compactOdds : odds).format(oneIn);
        row.insertCell().textContent = percentages.format(count / total);
        row.insertCell().textContent = counts.format(count);
        if (isThreshold) row.setAttribute("aria-current", "true");
        body.append(row);
    }
    zntFrequency.replaceChildren(body);
    setLocalizedText(document.getElementById("znt-sample-size"), "zntSampleSize", total);

    const scroll = zntFrequency.closest(".znt-table-scroll");
    scroll.scrollTop = 0;
    if (thresholdIndex >= 0) {
        const row = zntFrequency.rows[thresholdIndex].getBoundingClientRect();
        scroll.scrollTop = row.top - scroll.getBoundingClientRect().top - (scroll.clientHeight - row.height) / 2;
    }
}

function zntBin(clicks, bv, useZnt) {
    return useZnt ? Math.floor(100 * bv / clicks) : clicks;
}

function buildZntHeatmapData(samples, useZnt) {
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

    const logMax = Math.log(maxCount);
    const orderedCells = Array.from(cells.values()).sort((a, b) => a.bv - b.bv || a.bin - b.bin);
    const rectangles = orderedCells.map(({ bin, bv, count }, i) => {
        const previous = orderedCells[i - 1], next = orderedCells[i + 1];
        // 同一行的相邻色块延伸到档位中心的中点，首尾保留原来的外边界。
        const startX = previous?.bv === bv ? (previous.bin + bin + 1) / 2 : bin;
        const endX = next?.bv === bv ? (bin + next.bin + 1) / 2 : bin + 1;
        const position = (zntColors.length - 1) * Math.log(count) / logMax;
        const lower = Math.min(zntColors.length - 2, Math.floor(position));
        const weight = position - lower;
        const channels = zntColors[lower].map((value, i) => Math.round(value + weight * (zntColors[lower + 1][i] - value)));
        return { bin, bv, startX, endX, color: "rgb(" + channels.join(",") + ")" };
    });
    return { minX, maxX, minBv, maxBv, maxCount, rectangles };
}

function getZntHeatmapData() {
    const level = zntDifficulty.value, axis = zntXAxis.value;
    const key = level + ":" + axis;
    return zntHeatmapData[key] ??= buildZntHeatmapData(zntCounts[level], axis === "znt");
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
        zntCellDetails.textContent = zntCounts[zntDifficulty.value]
            .filter(([clicks, rowBv]) => rowBv === bv && zntBin(clicks, rowBv, useZnt) === bin)
            .map(([clicks, , count]) => "BV " + numberText(bv) + " · DOM " + numberText(clicks) + " · COUNT " + numberText(count))
            .join("\n");
    } else {
        zntCellDetails.textContent = "";
    }
    drawZntHeatmap();
}

function updateZntPage() {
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

zntXAxis.addEventListener("change", () => {
    resetZntView();
    drawZntHeatmap();
});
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
