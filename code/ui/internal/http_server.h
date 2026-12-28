#pragma once

#ifndef __EMSCRIPTEN__

#include <string>

#include "core/datastructure/vector.h"
#include "ui/internal/session.h"

namespace mss::ui {

struct HttpServer {
    void run(bool openBrowser);

  private:
    Session session;
    std::string host, token;
    vector<unsigned char> weights;
    void loadDefault();
    struct Connection;
};

} // 命名空间 mss::ui

#endif
