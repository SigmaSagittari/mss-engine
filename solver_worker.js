// 专用 Worker 中同步读取，让当前求解从第一次需要评分的位置继续。
function readNetworkWeights() {
    const request = new XMLHttpRequest();
    request.open("GET", "student_keep80.bin", false);
    request.responseType = "arraybuffer";
    try {
        request.send();
    } catch (error) {
        console.error(error);
        return new Uint8Array();
    }
    return request.status === 200 ? new Uint8Array(request.response) : new Uint8Array();
}

const session = Promise.resolve().then(() => {
    importScripts("mss_engine.js");
    return createMssEngine();
}).then((engine) => new engine.Session());

// 分裂专用 Worker 内部通过消息队列连续推进，控制消息可在两批之间插入。
const ticks = new MessageChannel();
let sampling = null;
ticks.port1.onmessage = () => {
    if (!sampling) return;
    if (sampling.engine.handle("/api/eff-tick", sampling.mode) === "1")
        ticks.port2.postMessage(null);
    else sampling = null;
};

onmessage = async ({ data: { path, body }, ports: [port] }) => {
    try {
        const engine = await session;
        const result = path === "/api/analyze-thrp/stream"
            ? engine.analyzeThrPStream(body, update => port.postMessage(JSON.parse(update)))
            : engine.handle(path, body);
        const data = JSON.parse(result);
        if (path === "/api/eff-board" && data.ok) {
            const fields = new URLSearchParams(body);
            if (fields.get("split") === "true") {
                const mode = fields.get("manual") === "true" ? "manual" : "pool";
                if (fields.get("action") === "stop" || data.minefield) {
                    if (sampling?.mode === mode) sampling = null;
                } else {
                    if (!sampling) ticks.port2.postMessage(null);
                    sampling = { engine, mode };
                }
            }
        }
        port.postMessage(data);
    } catch (error) {
        console.error(error);
        port.postMessage({ ok: false, errorCode: 34 }); // i18n.js 中的 WorkerFailed
    } finally {
        port.close();
    }
};
