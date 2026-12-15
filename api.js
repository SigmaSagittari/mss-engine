const token = document.querySelector('meta[name="mss-token"]').content;
const worker = token === "__MSS_TOKEN__" ? new Worker("./solver_worker.js") : null;

function send(path, body) {
    if (!worker) return fetch("/api/" + path, {
        method: "POST", headers: {"Content-Type": "application/json", "X-Mss-Token": token}, body
    }).then(response => response.json());
    return new Promise((resolve, reject) => {
        worker.onmessage = event => resolve(event.data);
        worker.onerror = reject;
        worker.postMessage({path: "/api/" + path, body});
    });
}

// 原生与 Worker 都只有一个会话，按输入顺序提交。
let tail = Promise.resolve();
export function request(path, data = {}) {
    const response = tail.then(() => send(path, JSON.stringify(data)));
    tail = response.catch(() => {});
    return response.then(reply => {
        if (!reply.ok) throw new Error(reply.error);
        return reply.data;
    });
}
