#include "ui/ui.h"

#ifndef __EMSCRIPTEN__
#include "ui/internal/http_server.h"
#endif

namespace mss::UI {

Config::Config(bool parallel)
    : position{{probability::ShapeSolver::Config::Order::Auto}}, searchNodeLimit(-1) {
    winRate.anytime = winrate::AnytimeSearch::Config{6, 3, 1, 100, winrate::AnytimeSearch::Config::Risk{100, 15}, {}};
    winRate.exact = winrate::BruteForce::Config{1000, parallel ? 5 : 1, winrate::BruteForce::Config::RootMode::Best};
}

#ifndef __EMSCRIPTEN__
void run(bool openBrowser) {
    Session session;
    HttpServer server(session);
    server.run(openBrowser);
}
#endif

}
