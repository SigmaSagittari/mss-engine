#include "ui/ui.h"

#ifndef __EMSCRIPTEN__
#include "ui/internal/http_server.h"
#endif

namespace mss::UI {

Config::Config(bool parallel)
    : position{{ShapeSolverConfig::Order::Auto}},
      anytime{-1, {6, 3, 1}},
      fiftyFifty{100, 15, 100, 1}, brute{1000, {false, parallel ? 5 : 1}} {}

#ifndef __EMSCRIPTEN__
void run(bool openBrowser) {
    Session session;
    HttpServer server(session);
    server.run(openBrowser);
}
#endif

}
