async function load() {
    importScripts("./mss.js");
    const module = await createMss({locateFile: file => new URL(file, self.location.href).href + self.location.search});
    const response = await fetch("./network.bin");
    if (response.ok) {
        const weights = new Uint8Array(await response.arrayBuffer());
        const address = module._malloc(weights.length);
        try {
            module.HEAPU8.set(weights, address);
            if (!module._session_load_model(address, weights.length)) console.error("Invalid network.bin");
        } finally {
            module._free(address);
        }
    }
    return module;
}

// 接口按顺序发请求。加载失败后不缓存失败状态，下一次可以重新加载。
let engine;
self.onmessage = async ({data}) => {
    try {
        engine ??= await load();
        engine.control = data.control;
        const reply = engine.ccall("session_handle", "string", ["string", "string"], [data.path, data.body]);
        postMessage(JSON.parse(reply));
    } catch (error) {
        postMessage({ok:false,error:String(error)});
    }
};
