#include "algo/winrate_engine/long_term_risk/fifty_fifty/template_data.h"

#include <algorithm>
#include <atomic>
#include <mutex>

#include "algo/winrate_engine/long_term_risk/fifty_fifty/template_catalog.h"
#include "core/compiler.h"

namespace mss::winrate {

struct TemplateData::Prefix {
    struct Check { Offset point; int skip, pattern; };

    vectorPool<Offset> points;
    vector<Pattern> patterns;
    vector<vectorPool<Blocker>::vector> blockerRanges;
    vectorPool<Blocker> blockers;
    vector<Root> roots;
    Grid<vectorPool<Root>::vector> starts;
    vector<Check> checks;
};

struct TemplateData::Table {
    static constexpr int catalogSize = sizeof(TemplateCatalog::patterns) / sizeof(TemplateCatalog::patterns[0]);

    vectorPool<Offset> points;
    vector<Pattern> patterns;
    int ends[catalogSize + 1]; // 每一前缀已生成的唯一棋形数。
    int built;
    Prefix entries[catalogSize + 1];
    std::atomic<bool> ready[catalogSize + 1];
    std::mutex writer;

    Table() : ends{0}, built(0), ready{} {}
};

struct TemplateData::Workspace {
    struct TrieNode { Offset point; int child, sibling, output; };
    struct RootEntry { Offset safe; Root root; };
    vector<TrieNode> trie;
    vector<RootEntry> rootEntries;
};

TemplateData::Table &TemplateData::getTable() {
    static Table table;
    return table;
}

MSS_NOINLINE TemplateData::Workspace &TemplateData::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

int TemplateData::count() {
    return Table::catalogSize;
}

const TemplateData::Prefix &TemplateData::prefix(int limit) {
    Table &table = getTable();
    Prefix &rules = table.entries[limit];
    if (table.ready[limit].load(std::memory_order_acquire)) return rules;

    const std::lock_guard<std::mutex> lock(table.writer);
    if (table.ready[limit].load(std::memory_order_relaxed)) return rules;
    compileGeometry(table, limit);
    const int count = table.ends[limit];
    rules.patterns.resize(count);
    std::copy_n(table.patterns.data, count, rules.patterns.data);
    const vectorPool<Offset>::vector last = rules.patterns[count - 1].points;
    rules.points.data.resize(last.offset + last.count);
    std::copy_n(table.points.data.data, rules.points.data.size, rules.points.data.data);
    compileBlockers(rules);
    compileChecks(rules);
    compileRoots(rules);
    table.ready[limit].store(true, std::memory_order_release);
    return rules;
}

void TemplateData::compileGeometry(Table &table, int limit) {
    constexpr int maxHalf = [] {
        int maximum = 0;
        for (std::string_view pattern : TemplateCatalog::patterns) {
            int count = 0;
            for (char cell : pattern) count += cell == 'A';
            maximum = std::max(maximum, count);
        }
        return maximum;
    }();
    vector<Pattern> &patterns = table.patterns;
    vectorPool<Offset> &points = table.points;
    while (table.built < limit) {
        const std::string_view source = TemplateCatalog::patterns[table.built];
        Offset groups[2][maxHalf];
        int sizes[2] = {};
        Offset point{0, 0};
        for (char cell : source) {
            if (cell == '/') point = {point.row + 1, 0};
            else {
                if (cell == 'A' || cell == 'B') {
                    const int group = cell == 'B';
                    groups[group][sizes[group]++] = point;
                }
                ++point.col;
            }
        }
        const int half = sizes[0], coreCount = 2 * half;
        for (int turn = 0; turn < 4; ++turn) for (int mirror = 0; mirror < 2; ++mirror) {
            Offset core[2 * maxHalf];
            for (int i = 0; i < coreCount; ++i) {
                Offset rotated = groups[i / half][i % half];
                for (int k = 0; k < turn; ++k) rotated = {rotated.col, -rotated.row};
                if (mirror) rotated.col = -rotated.col;
                core[i] = rotated;
            }
            const auto less = [](Offset a, Offset b) { return a.row != b.row ? a.row < b.row : a.col < b.col; };
            // 每组最多七格。小数组用插入排序，避免通用排序的分派。
            for (int group = 0; group < 2; ++group) {
                const int begin = group * half;
                for (int i = begin + 1; i < begin + half; ++i) {
                    const Offset cell = core[i];
                    int j = i;
                    while (j > begin && less(cell, core[j - 1])) {
                        core[j] = core[j - 1];
                        --j;
                    }
                    core[j] = cell;
                }
            }
            if (less(core[half], core[0])) std::swap_ranges(core, core + half, core + half);
            const Offset anchor = core[0];
            for (int i = 0; i < coreCount; ++i) core[i] = core[i] - anchor;
            bool duplicate = false;
            for (int i = 0; i < (int)patterns.size && !duplicate; ++i) {
                const Pattern &pattern = patterns[i];
                if (pattern.half == half)
                    duplicate = std::equal(core, core + coreCount, points.span(pattern.points).begin());
            }
            if (duplicate) continue;

            vectorPool<Offset>::vector range = points.push_back();
            for (int i = 0; i < coreCount; ++i) points.push_back(range, core[i]);
            // 外圈格若相邻 A、B 数量不同，必须封住才能保持数字不变。
            for (int i = 0; i < coreCount; ++i) for (int dr = -1; dr <= 1; ++dr) for (int dc = -1; dc <= 1; ++dc) {
                const Offset wall = core[i] + Offset{dr, dc};
                if (std::find(core, core + coreCount, wall) != core + coreCount) continue;
                int difference = 0;
                for (int j = 0; j < coreCount; ++j) {
                    const Offset delta = wall - core[j];
                    if (delta.row >= -1 && delta.row <= 1 && delta.col >= -1 && delta.col <= 1)
                        difference += j < half ? 1 : -1;
                }
                if (difference && std::find(points.span(range).begin() + coreCount, points.span(range).end(), wall) == points.span(range).end())
                    points.push_back(range, wall);
            }
            std::sort(points.span(range).begin() + coreCount, points.span(range).end(), less);
            patterns.push_back({range, half});
        }
        table.ends[++table.built] = patterns.size;
    }
}

void TemplateData::compileBlockers(Prefix &rules) {
    const int patternCount = (int)rules.patterns.size;
    rules.blockerRanges.resize(patternCount);
    const auto less = [](Offset a, Offset b) { return a.row != b.row ? a.row < b.row : a.col < b.col; };
    for (int index = 0; index < patternCount; ++index) {
        const Pattern &parent = rules.patterns[index];
        const Offset *body = rules.points.span(parent.points).begin();
        vectorPool<Blocker>::vector range = rules.blockers.push_back();
        for (int childId = 0; childId < patternCount; ++childId) {
            const Pattern &child = rules.patterns[childId];
            if (child.half >= parent.half) continue;
            const span<const Offset> points = span<const Offset>(rules.points.span(child.points).begin(), (int)child.points.count);
            for (int slot = 0; slot < parent.half * 2; ++slot) {
                const Offset offset = body[slot];
                const bool flipped = slot >= parent.half;
                bool contained = true;
                for (int i = 1; i < child.half * 2 && contained; ++i) {
                    const Offset *group = body + ((i >= child.half) != flipped) * parent.half;
                    contained = std::binary_search(group, group + parent.half, points[i] + offset, less);
                }
                if (!contained) continue;
                bool first = false, second = false;
                for (int i = child.half * 2; i < points.size; ++i) {
                    first |= std::binary_search(body, body + parent.half, points[i] + offset, less);
                    second |= std::binary_search(body + parent.half, body + parent.half * 2, points[i] + offset, less);
                }
                if (!(first && second)) rules.blockers.push_back(range, {offset, childId});
            }
        }
        rules.blockerRanges[index] = range;
    }
}

void TemplateData::compileChecks(Prefix &rules) {
    vector<Workspace::TrieNode> &nodes = getWorkspace().trie;
    vector<Prefix::Check> &checks = rules.checks;
    checks.resize(0);
    nodes.resize(0);
    nodes.push_back({{}, -1, -1, -1});
    for (int id = 0; id < (int)rules.patterns.size; ++id) {
        const Pattern &pattern = rules.patterns[id];
        int node = 0;
        for (int i = 1; i < pattern.half * 2; ++i) {
            const Offset point = span<const Offset>(rules.points.span(pattern.points).begin(), (int)pattern.points.count)[i];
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
    auto emit = [&]<typename Emit>(const Emit &self, int node) -> void {
        const int index = checks.size;
        checks.push_back({nodes[node].point, 0, nodes[node].output});
        for (int child = nodes[node].child; child >= 0; child = nodes[child].sibling) self(self, child);
        checks[index].skip = checks.size;
    };
    for (int child = nodes[0].child; child >= 0; child = nodes[child].sibling) emit(emit, child);
}

void TemplateData::compileRoots(Prefix &rules) {
    vector<Workspace::RootEntry> &entries = getWorkspace().rootEntries;
    entries.resize(0);
    int radius = 0;
    for (int id = 0; id < (int)rules.patterns.size; ++id) {
        const Pattern &pattern = rules.patterns[id];
        const span<const Offset> points = span<const Offset>(rules.points.span(pattern.points).begin(), (int)pattern.points.count);
        for (int slot = 0; slot < pattern.half * 2; ++slot) {
            const Offset safe = points[slot < pattern.half ? pattern.half : 0] - points[slot];
            radius = std::max({radius, safe.row, -safe.row, safe.col, -safe.col});
            entries.push_back({safe, {id, slot}});
        }
    }
    rules.starts.resize(2 * radius + 1, 2 * radius + 1, {0, 0});
    std::sort(entries.data, entries.data + entries.size, [](const Workspace::RootEntry &a, const Workspace::RootEntry &b) {
        return a.safe.row != b.safe.row ? a.safe.row < b.safe.row : a.safe.col < b.safe.col;
    });
    rules.roots.resize(entries.size);
    for (int i = 0; i < (int)entries.size;) {
        const Offset safe = entries[i].safe;
        const int begin = i;
        do {
            rules.roots[i] = entries[i].root;
            ++i;
        } while (i < (int)entries.size && entries[i].safe == safe);
        vectorPool<Root>::vector &range = rules.starts[safe.row + radius][safe.col + radius];
        range.offset = begin;
        range.count = i - begin;
    }
}

span<const TemplateData::Root> TemplateData::roots(const Prefix &rules, Offset safeOffset) {
    const int radius = rules.starts.rows() / 2;
    const int row = safeOffset.row + radius, col = safeOffset.col + radius;
    if ((unsigned int)row >= (unsigned int)rules.starts.rows() || (unsigned int)col >= (unsigned int)rules.starts.cols()) return {};
    const vectorPool<Root>::vector range = rules.starts[row][col];
    return {rules.roots.data + range.offset, (int)range.count};
}

span<const TemplateData::Pattern> TemplateData::patterns(const Prefix &rules) {
    return {rules.patterns.data, (int)rules.patterns.size};
}

span<const TemplateData::Blocker> TemplateData::blockers(const Prefix &rules, int pattern) {
    const vectorPool<Blocker>::vector range = rules.blockerRanges[pattern];
    return {rules.blockers.data.data + range.offset, (int)range.count};
}

const vectorPool<TemplateData::Offset> &TemplateData::points(const Prefix &rules) {
    return rules.points;
}

void TemplateData::scan(const Prefix &rules, const Grid<unsigned char> &eligible, vector<Match> &matches) {
    matches.resize(0);
    const int rows = eligible.rows(), cols = eligible.cols();
    for (int row = 0; row < rows; ++row) for (int col = 0; col < cols; ++col) {
        if (!eligible[row][col]) continue;
        for (int i = 0; i < (int)rules.checks.size;) {
            const Prefix::Check &check = rules.checks[i];
            const int r = row + check.point.row, c = col + check.point.col;
            if ((unsigned int)r >= (unsigned int)rows || (unsigned int)c >= (unsigned int)cols || !eligible[r][c]) {
                i = check.skip;
                continue;
            }
            ++i;
            if (check.pattern >= 0) matches.push_back({{row, col}, check.pattern});
        }
    }
}

} // 命名空间 mss::winrate
