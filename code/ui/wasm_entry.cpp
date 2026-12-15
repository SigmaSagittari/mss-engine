#ifdef __EMSCRIPTEN__

#include "ui/internal/session.h"

#include <emscripten/emscripten.h>

#include "core/compiler.h"

namespace mss::ui {

struct Worker {
    struct Workspace {
        Session session;
        std::string response;
    };

    MSS_NOINLINE Workspace &getWorkspace() {
        static thread_local Workspace workspace;
        return workspace;
    }
};

} // 命名空间 mss::ui

// Worker 串行调用，响应字符串由此端持有，下次请求前读取。
extern "C" EMSCRIPTEN_KEEPALIVE const char *session_handle(const char *path, const char *body) {
    std::string &response = mss::ui::Worker().getWorkspace().response;
    response = mss::ui::Worker().getWorkspace().session.handle(path, body);
    return response.c_str();
}

extern "C" EMSCRIPTEN_KEEPALIVE int session_load_model(int rows, int cols, const float *weights, int count) {
    return mss::ui::Worker().getWorkspace().session.loadModel(rows, cols, {weights, count});
}

#endif
