#include "algo/winrate_engine/fifty_fifty/templates/template_data.h"

#include <algorithm>
#include <atomic>
#include <mutex>

#include "algo/winrate_engine/fifty_fifty/templates/template_catalog.h"

namespace mss {

struct FiftyFiftyData::Table {
    static constexpr int patternCount = sizeof(FiftyFiftyCatalog::patterns) / sizeof(FiftyFiftyCatalog::patterns[0]);
    static_assert(std::atomic<const Compiled *>::is_always_lock_free);

    std::atomic<const Compiled *> slots[patternCount + 1];
    std::mutex writer;

    Table() : slots{} {}
    Table(const Table &) = delete;
    Table &operator=(const Table &) = delete;

    ~Table() {
        for (const std::atomic<const Compiled *> &slot : slots)
            delete slot.load(std::memory_order_relaxed);
    }
};

struct FiftyFiftyData::Node { Point point; int child, sibling, output; };

struct FiftyFiftyData::Workspace {
    vector<Node> nodes;
};

MSS_NOINLINE FiftyFiftyData::Table &FiftyFiftyData::getTable() {
    static Table table;
    return table;
}

MSS_NOINLINE FiftyFiftyData::Workspace &FiftyFiftyData::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

int FiftyFiftyData::count() const {
    return Table::patternCount;
}

const FiftyFiftyData::Compiled &FiftyFiftyData::get(int prefix) {
    Table &table = getTable();
    if (const Compiled *entry = table.slots[prefix].load(std::memory_order_acquire)) return *entry;
    return compile(table, prefix);
}

MSS_NOINLINE const FiftyFiftyData::Compiled &FiftyFiftyData::compile(Table &table, int prefix) {
    const std::lock_guard<std::mutex> lock(table.writer);
    if (const Compiled *entry = table.slots[prefix].load(std::memory_order_relaxed)) return *entry;

    Compiled *compiled = new Compiled;
    for (int i = 0; i < prefix; ++i) compilePattern(*compiled, FiftyFiftyCatalog::patterns[i]);
    compileBlockers(*compiled);
    compileChecks(*compiled);
    compileRoots(*compiled);
    table.slots[prefix].store(compiled, std::memory_order_release);
    return *compiled;
}

void FiftyFiftyData::sortGroup(Point *group, int count) {
    for (int i = 1; i < count; ++i) {
        const Point point = group[i];
        int j = i;
        while (j > 0 && point < group[j - 1]) { group[j] = group[j - 1]; --j; }
        group[j] = point;
    }
}

void FiftyFiftyData::compilePattern(Compiled &compiled, const char *text) {
    constexpr int maxHalf = [] {
        int maximum = 0;
        for (const char *pattern : FiftyFiftyCatalog::patterns) {
            int count = 0;
            for (const char *cell = pattern; *cell; ++cell) count += *cell == 'A';
            maximum = (std::max)(maximum, count);
        }
        return maximum;
    }();
    Point groups[2][maxHalf];
    int sizes[2] = {};
    Point point{0, 0};
    for (; *text; ++text) {
        if (*text == '/') point = {point.row + 1, 0};
        else {
            if (*text == 'A' || *text == 'B') {
                const int group = *text == 'B';
                groups[group][sizes[group]++] = point;
            }
            ++point.col;
        }
    }
    const int half = sizes[0], coreCount = 2 * half;
    for (int turn = 0; turn < 4; ++turn) for (int mirror = 0; mirror < 2; ++mirror) {
        Point core[2 * maxHalf];
        for (int i = 0; i < coreCount; ++i) {
            Point rotated = groups[i / half][i % half];
            for (int k = 0; k < turn; ++k) rotated = {rotated.col, -rotated.row};
            if (mirror) rotated.col = -rotated.col;
            core[i] = rotated;
        }
        sortGroup(core, half);
        sortGroup(core + half, half);
        if (core[half] < core[0]) std::swap_ranges(core, core + half, core + half);
        const Point anchor = core[0];
        for (int i = 0; i < coreCount; ++i) core[i] = core[i] - anchor;
        bool duplicate = false;
        for (int i = 0; i < (int)compiled.patterns.size && !duplicate; ++i) {
            const Pattern &pattern = compiled.patterns[i];
            if (pattern.half == half)
                duplicate = std::equal(core, core + coreCount, compiled.points.span(pattern.points).begin());
        }
        if (duplicate) continue;

        vectorPool<Point>::vector points = compiled.points.push_back();
        for (int i = 0; i < coreCount; ++i) compiled.points.push_back(points, core[i]);
        // 外圈格若相邻 A、B 数量不同，必须封住才能保持数字不变。
        for (int i = 0; i < coreCount; ++i) for (int dr = -1; dr <= 1; ++dr) for (int dc = -1; dc <= 1; ++dc) {
            const Point wall = core[i] + Point{dr, dc};
            if (std::find(core, core + coreCount, wall) != core + coreCount) continue;
            int difference = 0;
            for (int j = 0; j < coreCount; ++j) {
                const Point delta = wall - core[j];
                if (delta.row >= -1 && delta.row <= 1 && delta.col >= -1 && delta.col <= 1)
                    difference += j < half ? 1 : -1;
            }
            if (difference && std::find(compiled.points.span(points).begin() + coreCount, compiled.points.span(points).end(), wall) == compiled.points.span(points).end())
                compiled.points.push_back(points, wall);
        }
        std::sort(compiled.points.span(points).begin() + coreCount, compiled.points.span(points).end());
        compiled.patterns.push_back({points, half, {}});
    }
}

void FiftyFiftyData::compileBlockers(Compiled &compiled) {
    for (int index = 0; index < (int)compiled.patterns.size; ++index) {
        Pattern &parent = compiled.patterns[index];
        const Point *body = compiled.points.span(parent.points).begin();
        parent.blockers = compiled.blockers.push_back();
        for (int childId = 0; childId < (int)compiled.patterns.size; ++childId) {
            const Pattern &child = compiled.patterns[childId];
            if (child.half >= parent.half) continue;
            const Point *points = compiled.points.span(child.points).begin();
            for (int slot = 0; slot < parent.half * 2; ++slot) {
                const Point offset = body[slot];
                const bool flipped = slot >= parent.half;
                bool contained = true;
                for (int i = 1; i < child.half * 2 && contained; ++i) {
                    const Point *group = body + ((i >= child.half) != flipped) * parent.half;
                    contained = std::binary_search(group, group + parent.half, points[i] + offset);
                }
                if (!contained) continue;
                bool first = false, second = false;
                for (int i = child.half * 2; i < (int)child.points.count; ++i) {
                    first |= std::binary_search(body, body + parent.half, points[i] + offset);
                    second |= std::binary_search(body + parent.half, body + parent.half * 2, points[i] + offset);
                }
                if (!(first && second)) compiled.blockers.push_back(parent.blockers, {childId, offset});
            }
        }
    }
}

void FiftyFiftyData::emit(Compiled &compiled, const vector<Node> &nodes, int node) {
    const int check = compiled.checks.size;
    compiled.checks.push_back({nodes[node].point, 0, nodes[node].output});
    for (int child = nodes[node].child; child >= 0; child = nodes[child].sibling)
        emit(compiled, nodes, child);
    compiled.checks[check].skip = compiled.checks.size;
}

void FiftyFiftyData::compileChecks(Compiled &compiled) {
    Workspace &workspace = getWorkspace();
    vector<Node> &nodes = workspace.nodes;
    nodes.resize(0);
    nodes.push_back({{}, -1, -1, -1});
    for (int id = 0; id < (int)compiled.patterns.size; ++id) {
        const Pattern &pattern = compiled.patterns[id];
        int node = 0;
        for (int i = 1; i < pattern.half * 2; ++i) {
            const Point point = compiled.points.span(pattern.points)[i];
            int child = nodes[node].child;
            while (child >= 0 && !(nodes[child].point == point)) child = nodes[child].sibling;
            if (child < 0) {
                child = nodes.size;
                nodes.push_back({point, -1, nodes[node].child, -1});
                nodes[node].child = child;
            }
            node = child;
        }
        // 本体坐标序列及其长度已唯一确定 A、B 分组。
        nodes[node].output = id;
    }
    for (int child = nodes[0].child; child >= 0; child = nodes[child].sibling) emit(compiled, nodes, child);
}

void FiftyFiftyData::compileRoots(Compiled &compiled) {
    vector<Rooted> &roots = compiled.roots.data;
    int radius = 0;
    for (int id = 0; id < (int)compiled.patterns.size; ++id) {
        const Pattern &pattern = compiled.patterns[id];
        for (int slot = 0; slot < pattern.half * 2; ++slot) {
            const Point safe = compiled.points.span(pattern.points)[slot < pattern.half ? pattern.half : 0] - compiled.points.span(pattern.points)[slot];
            radius = (std::max)({radius, safe.row, -safe.row, safe.col, -safe.col});
            roots.push_back({safe, id, slot});
        }
    }
    compiled.starts.resize(2 * radius + 1, 2 * radius + 1, {});
    std::sort(roots.data, roots.data + roots.size, [](const Rooted &a, const Rooted &b) { return a.safe < b.safe; });
    for (int i = 0; i < (int)roots.size;) {
        const Point safe = roots[i].safe;
        const int begin = i++;
        while (i < (int)roots.size && roots[i].safe == safe) ++i;
        compiled.starts[safe.row + radius][safe.col + radius] = {std::size_t(begin), std::size_t(i - begin)};
    }
}

} // 命名空间 mss
