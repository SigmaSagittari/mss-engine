#ifdef __EMSCRIPTEN__

#include "ui/internal/session.h"

#include <emscripten/emscripten.h>

extern "C" EMSCRIPTEN_KEEPALIVE mss::ui::Session *session_create() {
    return new mss::ui::Session();
}

extern "C" EMSCRIPTEN_KEEPALIVE int session_handle(mss::ui::Session *session, double id, const char *path, const char *body, int progress) {
    return session->handle(path, body, [id](const std::string &message, bool final) {
        EM_ASM({ Module.publish($0, JSON.parse(UTF8ToString($1)), $2); }, id, message.c_str(), final);
        return true;
    }, progress != 0);
}

extern "C" EMSCRIPTEN_KEEPALIVE int session_resume(mss::ui::Session *session, int shared) {
    if (!shared) return session->resume({});
    return session->resume([session] {
        char path[49];
        if (!EM_ASM_INT({ return Module.poll($0); }, path)) return;
        const long long id = (long long)EM_ASM_DOUBLE({ return Module.target; });
        const int revision = EM_ASM_INT({ return Module.revision; });
        const int detail = EM_ASM_INT({ return Module.detail; });
        session->signal(path, id, revision, detail);
    });
}

extern "C" EMSCRIPTEN_KEEPALIVE int session_load_model(mss::ui::Session *session, const unsigned char *weights, int bytes) {
    return session->loadModel({weights, bytes});
}

#endif
