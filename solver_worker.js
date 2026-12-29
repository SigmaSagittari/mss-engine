importScripts("./mss.js?t=1798523330");

async function load() {
    const module = await createMss({locateFile: file => new URL(file, self.location.href).href + self.location.search});
    const response = await fetch("./network.bin?t=1798523330");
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

const ready = load();
self.onmessage = async ({data}) => {
    const module = await ready;
    module.control = data.control;
    const reply = module.ccall("session_handle", "string", ["string", "string"], [data.path, data.body]);
    postMessage(JSON.parse(reply));
};
