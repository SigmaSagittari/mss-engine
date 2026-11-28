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
