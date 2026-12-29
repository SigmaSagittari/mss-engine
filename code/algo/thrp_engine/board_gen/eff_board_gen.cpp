#include "algo/thrp_engine/board_gen/eff_board_gen.h"

#include "algo/thrp_engine/board_gen/beginner.h"
#include "algo/thrp_engine/board_gen/board_draw.h"
#include "algo/thrp_engine/board_gen/expert.h"
#include "algo/thrp_engine/board_gen/intermediate.h"
#include "algo/thrp_engine/dom/dom_solver.h"
#include "core/assert.h"

namespace mss::thrp {

EffBoardGen::Estimate EffBoardGen::estimate(const Grid<char> &mines, Ratio target) {
    return BoardEstimate().estimate(mines, target);
}

void EffBoardGen::prepareFind(int rows, int cols, int mines, U128 seed, const Config &config, Result &result) {
    assert_(rows > 0 && cols > 0 && mines >= 0 && mines < 1LL * rows * cols, "盘面尺寸或雷数无效");
    assert_(config.genericMargin >= 0, "复核余量不能为负");
    assert_(config.target.numerator > 0 && config.target.denominator > 0, "效率门槛须为有限正数");
    result.threeBV = 0;
    result.dom = -1;
    result.attempts = result.domCalls = 0;
    result.opening.clear();
    result.nextSeed = seed;
}

bool EffBoardGen::tryOnce(int rows, int cols, int mines, const Config &config, Result &result) {
    result.seed = result.nextSeed;
    ++result.attempts;
    const Ratio target = config.target;
    const bool middle = rows == 16 && cols == 16 && mines == 40;
    const bool expert = rows == 16 && cols == 30 && mines == 99;
    BoardDraw draw(result.seed);
    bool hit;
    if (middle && target >= Ratio(8, 5))
        hit = Intermediate().tryBoard(draw, target, config.verifyDom, result);
    else if (rows == 9 && cols == 9 && mines == 10)
        hit = Beginner().tryBoard(draw, target, config.verifyDom, result);
    else if (expert && target >= Ratio(13, 10))
        hit = Expert().tryBoard(draw, target, config.verifyDom, result);
    else {
        Grid<char> &candidate = result.mines;
        candidate.resize(rows, cols, 0);
        draw.deal(candidate, mines);
        // 中级低于首个校准档时，开启复核就不按估算差距淘汰。
        const int margin = config.verifyDom ? (expert ? 9 : config.genericMargin) : 0;
        BoardEstimate::Scan scan;
        hit = BoardEstimate().scan(candidate, target, margin, middle && config.verifyDom, {}, scan, result.opening);
        // 无零区也能通过双击达标。开启复核时为这类盘返回精确击数，开局提示保持为空。
        if (hit && config.verifyDom && (scan.best > scan.budget || !result.opening.size)) {
            ++result.domCalls;
            result.dom = Dom().minimum(candidate, scan.budget);
            hit = result.dom >= 0;
        }
        if (hit) result.threeBV = scan.threeBV;
    }
    result.nextSeed = {draw.next(), draw.next()};
    return hit;
}

} // 命名空间 mss::thrp
