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

onmessage = async ({ data: { path, body }, ports: [port] }) => {
    try {
        const engine = await session;
        const result = path === "/api/analyze-thrp/stream"
            ? engine.analyzeThrPStream(body, update => port.postMessage(JSON.parse(update)))
            : engine.handle(path, body);
        port.postMessage(JSON.parse(result));
    } catch (error) {
        console.error(error);
        port.postMessage({ ok: false, errorCode: 34 }); // i18n.js 中的 WorkerFailed
    } finally {
        port.close();
    }
};
