async function load() {
    importScripts("./mss.js?t=1798739852");
    const module = await createMss({locateFile: file => new URL(file, self.location.href).href + self.location.search});
    module.session = module._session_create();
    const response = await fetch("./network.bin?t=1798739852");
    if (response.ok) {
        const weights = new Uint8Array(await response.arrayBuffer());
        const address = module._malloc(weights.length);
        try {
            module.HEAPU8.set(weights, address);
            if (!module._session_load_model(module.session, address, weights.length)) console.error("Invalid network.bin");
        } finally {
            module._free(address);
        }
    }
    module.poll = address => {
        const sequence = Atomics.load(signals,0);
        if (sequence === seen) return 0;
        module.target = (signals[1] >>> 0) + signals[2] * 4294967296;
        module.revision = signals[3];
        module.detail = signals[4];
        module.HEAPU8.set(new Uint8Array(signals.buffer,20,49),address);
        acknowledge(sequence);
        return 1;
    };
    module.publish = (id,message,final) => {
        if (!id) return;
        if (final) jobs.delete(id);
        postMessage({id,message});
    };
    return module;
}

const jobs = new Set(), inbox = [];
const encoder = new TextEncoder();
let engine, busy, signals, resume, seen = 0, received = 0;
function acknowledge(sequence) {
    if (sequence <= seen) return;
    seen = sequence;
    postMessage({ack:sequence});
}

async function drain() {
    if (busy) return;
    clearTimeout(resume);
    busy = true;
    try {
        engine ??= await load();
        for (;;) {
            while (inbox.length) {
                const {id,path,body,progress} = inbox.shift();
                // 复盘正文可能超过 Wasm 栈容量，字符串只在同步调用期间借用。
                const bytes = encoder.encode(body);
                const address = engine._malloc(bytes.length+1);
                try {
                    engine.HEAPU8.set(bytes,address);
                    engine.HEAPU8[address+bytes.length] = 0;
                    const accepted = engine.ccall("session_handle","number",["number","number","string","number","number"],
                                                  [engine.session,id,path,address,Number(progress ?? false)]);
                    if (!accepted) engine.publish(id,{ok:false,error:"InvalidRequest"},true);
                } finally {
                    engine._free(address);
                }
            }
            // 检查点可能已读到路径，但对应的正文还在消息队列里。
            if (seen > received) return;
            const more = engine.ccall("session_resume","number",["number","number"],[engine.session,signals ? 1 : 0]);
            if (!more) return;
            if (!signals) {
                resume = setTimeout(drain,0);
                return;
            }
        }
    } catch (error) {
        for (const id of jobs) postMessage({id,message:{ok:false,error:String(error)}});
        jobs.clear();
        inbox.length = 0;
        engine = null;
    } finally {
        busy = false;
    }
}

self.onmessage = ({data}) => {
    if (data.signals) {
        signals = data.signals;
        return;
    }
    if (signals) {
        received = data.sequence;
        acknowledge(received);
    }
    for (const packet of signals ? [data] : data) {
        if (packet.id) jobs.add(packet.id);
        inbox.push(packet);
    }
    clearTimeout(resume);
    resume = setTimeout(drain,0);
};
