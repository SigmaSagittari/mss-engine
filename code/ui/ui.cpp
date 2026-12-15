#include "ui/ui.h"

#ifndef __EMSCRIPTEN__

#include "ui/internal/http_server.h"

namespace mss::ui {

void Ui::run(bool openBrowser) { HttpServer().run(openBrowser); }

} // 命名空间 mss::ui

#endif
