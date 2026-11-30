const token = document.querySelector('meta[name="mss-token"]').content;

// Anytime 启动成功后返回更新序列；其余请求返回最终结果。
async function requestApi(path, fields = {}, { signal, onProgress } = {}) {
    const searchStart = path === "/api/anytime-search/start";
    if (!token) {
        // 普通 Wasm 请求等待本批结束。只有 ThrP 流的取消会终止 Worker。
        const result = await wasmRequest(path, fields, onProgress, onProgress ? signal : undefined);
        if (onProgress) {
            signal?.throwIfAborted();
            if (!result) throw new UiError("thrpDisconnected");
        }
        const data = requireApiSuccess(result);
        return searchStart ? pollSearch(signal) : data;
    }

    const response = await fetch(path, {
        method: "POST",
        headers: { "Content-Type": "application/x-www-form-urlencoded", "X-Mss-Token": token },
        body: new URLSearchParams(fields),
        signal
    });
    if (!searchStart && !onProgress)
        return requireApiSuccess(await readApiJson(response), response);
    if (!response.ok || !response.headers.get("Content-Type")?.startsWith("text/event-stream")) {
        requireApiSuccess(await readApiJson(response), response);
        throw new UiError("requestFailed");
    }

    const events = readEventStream(response, signal);
    if (searchStart) return events;
    let result;
    for await (const event of events) {
        if (event.progress) onProgress(event.progress);
        else result = event;
    }
    signal?.throwIfAborted();
    if (!result) throw new UiError("thrpDisconnected");
    return requireApiSuccess(result);
}

function readApiJson(response) {
    if (!response.ok && !response.headers.get("Content-Type")?.startsWith("application/json"))
        throw new UiError("httpFailed", response.status);
    return response.json();
}

function requireApiSuccess(result, response) {
    if ((!response || response.ok) && result.ok) return result;
    const code = result.errorCode;
    if (Number.isInteger(code))
        throw Object.hasOwn(messages, code) ? new UiError(code) : new UiError("unknownErrorCode", code);
    if (response && !response.ok) throw new UiError("httpFailed", response.status);
    throw new UiError("requestFailed");
}

async function* pollSearch(signal) {
    while (!signal.aborted) {
        const result = await requestApi("/api/anytime-search/update");
        if (signal.aborted) break;
        yield result;
        if (!signal.aborted)
            await new Promise(resolve => setTimeout(resolve, result.paused ? 100 : 0));
    }
}

async function* readEventStream(response, signal) {
    const reader = response.body.getReader();
    const decoder = new TextDecoder();
    let pending = "";
    try {
        while (!signal?.aborted) {
            const { value, done } = await reader.read();
            if (done || signal?.aborted) break;
            pending += decoder.decode(value, { stream: true });
            let end;
            while (!signal?.aborted && (end = pending.indexOf("\n\n")) >= 0) {
                const event = pending.slice(0, end);
                pending = pending.slice(end + 2);
                yield JSON.parse(event.slice(6));
            }
        }
    } finally {
        reader.releaseLock();
    }
}
