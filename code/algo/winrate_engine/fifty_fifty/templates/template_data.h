#pragma once

#include "algo/probability_engine/observed_board/observed_board.h"
#include "core/compiler.h"
#include "core/datastructure/grid.h"
#include "core/datastructure/vector_pool.h"

namespace mss {

struct FiftyFiftyData {
    struct Point {
        int row, col;

        bool operator==(const Point &other) const = default;
        bool operator<(const Point &other) const { return row == other.row ? col < other.col : row < other.row; }
        Point operator+(Point other) const { return {row + other.row, col + other.col}; }
        Point operator-(Point other) const { return {row - other.row, col - other.col}; }
        // 盘外返回 -1，封口匹配把盘外视为已封住。
        ObservedBoard::CellId cell(Point anchor, int rows, int cols) const {
            const Point point = anchor + *this;
            return point.row >= 0 && point.row < rows && point.col >= 0 && point.col < cols ? point.row * cols + point.col : -1;
        }
    };

    struct Blocker { int pattern; Point offset; };
    struct Pattern {
        vectorPool<Point>::vector points; // 依次为 A 组、B 组、封口格。
        int half;
        vectorPool<Blocker>::vector blockers;
    };
    struct Rooted { Point safe; int pattern, slot; };
    struct Check { Point point; int skip, pattern; };

    struct Compiled {
        vectorPool<Point> points;
        vectorPool<Blocker> blockers;
        vector<Pattern> patterns;
        vectorPool<Rooted> roots;
        Grid<vectorPool<Rooted>::vector> starts; // 按相对必安格的偏移查 roots。
        vector<Check> checks; // 本体检查失败跳到 skip；成功且 pattern 非负时输出匹配。
    };

    int count() const;

    // prefix 为 [1, count()]。返回的只读引用在进程生命周期内有效。
    const Compiled &get(int prefix);

  private:
    struct Table;
    MSS_NOINLINE Table &getTable();
    MSS_NOINLINE const Compiled &compile(Table &table, int prefix);

    struct Node;
    struct Workspace;
    MSS_NOINLINE Workspace &getWorkspace();

    void sortGroup(Point *group, int count);
    void compilePattern(Compiled &compiled, const char *text);
    void compileBlockers(Compiled &compiled);
    void emit(Compiled &compiled, const vector<Node> &nodes, int node);
    void compileChecks(Compiled &compiled);
    void compileRoots(Compiled &compiled);
};

} // 命名空间 mss
