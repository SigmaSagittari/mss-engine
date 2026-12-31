const token = document.querySelector('meta[name="mss-token"]').content;
const native = token !== "__MSS_TOKEN__";
if (!native && !crossOriginIsolated && navigator.serviceWorker && !navigator.serviceWorker.controller) {
    navigator.serviceWorker.addEventListener("controllerchange", () => location.reload(), {once:true});
    navigator.serviceWorker.register("./coi-serviceworker.js").catch(() => {});
}
const worker = native ? null : new Worker("./solver_worker.js");
export const interruptible = native || crossOriginIsolated;
// 刷新页面仍沿用原生会话。以本页开始的微秒时间为起点，防止重用旧任务编号。
let serial = Math.floor(performance.timeOrigin * 1000);
let tail = Promise.resolve(), active;

function post(path, body) {
    return fetch("/api/" + path, {
        method:"POST", keepalive:path === "task/stop", headers:{"Content-Type":"application/json","X-Mss-Token":token}, body
    }).then(response => response.json());
}

export function interrupt() {
    if (!active || active.cancelled) return;
    active.cancelled = true;
    if (active.control) Atomics.or(active.control, 0, 1);
    if (native && active.sent) post("task/stop",String(active.id)).catch(() => {});
}
window.addEventListener("pagehide", interrupt);

async function monitor(task) {
    const valid = () => active === task && !task.cancelled;
    let requested;
    while (valid()) {
        await new Promise(resolve => setTimeout(resolve,100));
        if (!valid()) return;
        const detail = task.detail?.() ?? -1;
        const a = task.control;
        const now = performance.now();
        if (native) {
            const data = await post("task/progress",JSON.stringify({task:task.id,detail})).catch(() => null);
            // 原生请求取回上一拍的快照，速度按发起该次采样的时间计算。
            if (valid() && data) task.update(data,task.find ? now : requested);
        } else {
            if (task.find && requested && !(Atomics.load(a,0) & 2)) {
                task.update({attempts:(Atomics.load(a,2) >>> 0) + 4294967296*(Atomics.load(a,3) >>> 0),
                             domCalls:(Atomics.load(a,4) >>> 0) + 4294967296*(Atomics.load(a,5) >>> 0)});
            }
            Atomics.store(a,1,detail);
            Atomics.or(a,0,2);
        }
        requested = now;
    }
}

async function send(path, data, task) {
    if (task?.cancelled) return {cancelled:true};
    if (task) {
        task.sent = true;
        if (task.update && (native || task.control)) monitor(task);
    }
    const body = JSON.stringify(task ? {...data,task:task.id} : data);
    const reply = native ? await post(path,body) : await new Promise((resolve,reject) => {
        worker.onmessage = event => {
            if (!event.data.snapshot) resolve(event.data);
            else if (active === task && !task.cancelled) task.update(event.data.snapshot);
        };
        worker.onerror = reject;
        worker.postMessage({path:"/api/"+path, body, control:task?.control});
    });
    if (!reply.ok) throw new Error(reply.error);
    return reply.data;
}

// 会话变更串行提交。停止与进度走独立通道，不排在正在执行的计算后面。
export function request(path, data = {}, update, detail) {
    const long = path === "reviewer/next" || path === "play/eff/advance" || path === "play/result" ||
        path === "editor/inspect" && data.showDom ||
        path.startsWith("analysis/") && (path.endsWith("/start") || path.endsWith("/advance"));
    if (active && path !== "url/encode") interrupt();
    const task = long ? {id:++serial, update, detail, find:path === "play/eff/advance",
        control:!native && interruptible ? new Int32Array(new SharedArrayBuffer(24)) : null} : null;
    if (task) active = task;
    const response = tail.then(() => send(path,data,task)).finally(() => {
        if (active === task) active = null;
    });
    tail = response.catch(() => {});
    return response;
}
