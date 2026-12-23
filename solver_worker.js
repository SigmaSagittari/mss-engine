importScripts("./mss.js?t=1797994495");

async function load() {
    const module = await createMss({locateFile: file => new URL(file, self.location.href).href + self.location.search});
    const response = await fetch("./w64.f32?t=1797994495");
    if (response.ok) {
        const weights = new Float32Array(await response.arrayBuffer());
        const address = module._malloc(weights.byteLength);
        module.HEAPF32.set(weights, address / 4);
        module._session_load_model(16, 16, address, weights.length);
        module._free(address);
    }
    return module;
}

const ready = load();
self.onmessage = async ({data}) => {
    const module = await ready;
    module.control = data.control;
    const reply = module.ccall("session_handle", "string", ["string", "string"], [data.path, data.body]);
    postMessage(JSON.parse(reply));
};
