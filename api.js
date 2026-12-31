const token = document.querySelector('meta[name="mss-token"]').content;
const native = token !== "__MSS_TOKEN__";
if (!native && !crossOriginIsolated && navigator.serviceWorker && !navigator.serviceWorker.controller) {
    navigator.serviceWorker.addEventListener("controllerchange", () => location.reload(), {once:true});
    navigator.serviceWorker.register("./coi-serviceworker.js?t=1798739852").catch(() => {});
}
const worker = native ? null : new Worker("./solver_worker.js?t=1798739852");
let serial = Math.floor(performance.timeOrigin * 1000);
const pending = new Map();
let headers = Promise.resolve();

// 同一会话的请求按发出顺序交付。只等响应头，不等计算结束。
function post(path, body, progress, keepalive) {
    const response = headers.then(() => fetch(path, {
        method:"POST", keepalive, body,
        headers:{"Content-Type":"application/json","X-Mss-Token":token,
                 Accept:progress ? "application/x-ndjson" : "application/json"}
    }));
    headers = response.then(() => {}, () => {});
    return response;
}

// 单个信号占 80 字节。序号最后写入，Worker 确认读完才复用。正文只走 postMessage。
// 无共享内存时在批次间处理停止消息，单次不可拆分的调用须等其返回。
const signals = worker && crossOriginIsolated ? new Int32Array(new SharedArrayBuffer(80)) : null;
const outgoing = [];
let sequence = 0;
function transmit() {
    const packet = outgoing[0];
    const {target = 0, revision = 0, detail = -1, path} = packet;
    signals[1] = target;
    signals[2] = Math.floor(target / 4294967296);
    signals[3] = revision;
    signals[4] = detail;
    const bytes = new Uint8Array(signals.buffer,20);
    const length = !target && /^[\x20-\x7e]{1,48}$/.test(path) ? path.length : 0;
    for (let i = 0; i < length; ++i) bytes[i] = path.charCodeAt(i);
    bytes[length] = 0;
    packet.sequence = ++sequence;
    Atomics.store(signals,0,sequence);
    worker.postMessage(packet);
}
function send(packet) {
    if (outgoing.push(packet) !== 1) return;
    if (signals) transmit();
    else queueMicrotask(() => worker.postMessage(outgoing.splice(0)));
}
function control(path, data, target, revision, detail) {
    const body = JSON.stringify(data);
    if (worker) send({path,body,target,revision,detail,id:0});
    else post(path,body,false,true).then(response => response.json()).catch(console.error);
}

function progress(task, message) {
    if (!pending.has(task.id) || task.cancelled || task.revision !== message.revision) return;
    // 只合并已送达的结果。连接积压时也不能在一帧内连续重绘。
    const render = () => {
        task.timer = null;
        if (!pending.has(task.id) || task.cancelled || task.latest.revision !== task.revision) return;
        task.last = performance.now();
        task.update?.(task.latest.progress);
    };
    task.latest = message;
    if (task.timer) return;
    const delay = task.last + 100 - performance.now();
    if (delay > 0) task.timer = setTimeout(render,delay);
    else render();
}

async function stream(response, task) {
    if (!response.ok) throw new Error(response.statusText);
    const reader = response.body.getReader(), decoder = new TextDecoder();
    let text = "";
    for (;;) {
        const {done,value} = await reader.read();
        if (done) throw new Error("IncompleteResponse");
        text += decoder.decode(value,{stream:true});
        for (let end; (end = text.indexOf("\n")) >= 0;) {
            const message = JSON.parse(text.slice(0,end));
            text = text.slice(end+1);
            if (!message.progress) {
                reader.releaseLock();
                return message;
            }
            progress(task,message);
        }
    }
}

if (worker) {
    worker.onmessage = ({data:{id,message,ack}}) => {
        if (ack) {
            outgoing.shift();
            if (outgoing.length) transmit();
            return;
        }
        const task = pending.get(id);
        if (!task) return;
        if (message.progress) progress(task,message);
        else task.resolve(message);
    };
    worker.onerror = error => {
        for (const task of pending.values()) task.reject(error);
        outgoing.length = 0;
    };
    if (signals) worker.postMessage({signals});
}

async function dispatch(task, path, data) {
    try {
        const {id,detail,update} = task;
        const body = JSON.stringify({...data,task:id,detail});
        let reply;
        if (worker) {
            reply = await new Promise((resolve,reject) => {
                Object.assign(task,{resolve,reject});
                send({id,path,body,progress:!!update});
            });
        } else {
            const response = await post(path,body,!!update,false);
            if (!response.ok) throw new Error(response.statusText);
            reply = update ? await stream(response,task) : await response.json();
        }
        if (!reply.ok) throw new Error(reply.error);
        if (reply.cancelled) reply.data.cancelled = true;
        return reply.data;
    } finally {
        clearTimeout(task.timer);
        pending.delete(task.id);
    }
}

export function submit(path, data = {}, onProgress, initialDetail = -1) {
    const id = ++serial;
    const task = {id,update:onProgress,detail:initialDetail,revision:0,last:-100};
    pending.set(id,task);
    task.cancel = () => {
        if (!pending.has(id) || task.cancelled) return;
        task.cancelled = true;
        control("/api/task/stop",id,id);
    };
    function selectDetail(detail) {
        if (!pending.has(id) || task.cancelled || task.detail === detail) return;
        task.detail = detail;
        const revision = ++task.revision;
        control("/api/task/detail",{task:id,detail,revision},id,revision,detail);
    }
    return {id,cancel:task.cancel,selectDetail,result:dispatch(task,"/api/"+path,data)};
}

export function request(path, data) {
    return submit(path,data).result;
}
window.addEventListener("pagehide", () => {
    for (const task of pending.values()) task.cancel();
});
