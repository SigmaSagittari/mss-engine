#pragma once

#include "core/datastructure/grid.h"
#include "core/datastructure/span.h"
#include "core/datastructure/vector_pool.h"

namespace mss::winrate {

// 管理棋形目录、根偏移和封口格，按可用格扫描棋形本体。
struct TemplateData {
    struct Offset {
        int row, col;

        bool operator==(const Offset &other) const = default;
        Offset operator+(Offset other) const { return {row + other.row, col + other.col}; }
        Offset operator-(Offset other) const { return {row - other.row, col - other.col}; }
        // 投影到盘面后的格号，落在盘面外时返回 -1。
        int cell(Offset anchor, int rows, int cols) const {
            const Offset at = anchor + *this;
            return (unsigned int)at.row < (unsigned int)rows && (unsigned int)at.col < (unsigned int)cols
                ? at.row * cols + at.col : -1;
        }
    };

    struct Match { Offset anchor; int pattern; }; // anchor 是 A 组第一格，编号来自当前 Prefix。
    struct Blocker { Offset offset; int pattern; }; // offset 是小棋形相对大棋形锚点的偏移。
    struct Pattern {
        vectorPool<Offset>::vector points; // 相对于锚点的 A 组、等长的 B 组、封口格。
        int half;
    };
    struct Root { int pattern, slot; }; // 指定根格落在棋形本体的哪个位置。
    struct Prefix;

    int count();
    // limit 在 1 至 count()。已发布规则及查询切片在进程结束前有效。
    const Prefix &prefix(int limit);
    const vector<Pattern> &patterns(const Prefix &rules);
    const vectorPool<Offset> &points(const Prefix &rules);
    span<const Blocker> blockers(const Prefix &rules, int pattern);
    // safeOffset 为必安格相对于假定根雷的偏移。
    span<const Root> roots(const Prefix &rules, Offset safeOffset);
    // eligible 非零处可占据本体。按锚点和目录原顺序交付本体匹配。
    void scan(const Prefix &rules, const Grid<unsigned char> &eligible, vector<Match> &matches);

  private:
    struct Table;
    struct Workspace;
    Table &getTable();
    Workspace &getWorkspace();
    void compileGeometry(Table &table, int limit);
    void compileBlockers(Prefix &rules);
    void compileChecks(Prefix &rules);
    void compileRoots(Prefix &rules);
};

} // 命名空间 mss::winrate
