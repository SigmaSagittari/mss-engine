#pragma once

#include "core/datastructure/grid.h"
#include "game/position.h"

namespace mss::thrp {

struct ThreeBV {
    // 雷图以 1 表示雷，0 表示安全格。
    int threeBV(const Grid<char> &mines);
    // 雷图须与观测相容。按雷图区分孤立数字和零区边界，按已揭格计算已完成的 3BV。
    int solvedThreeBV(const Grid<char> &mines, const probability::ObservedBoard::Result &board);

  private:
    struct Workspace;
    Workspace &getWorkspace();
    int count(const Grid<char> &mines, const probability::ObservedBoard::Result *board);
};

} // 命名空间 mss::thrp
