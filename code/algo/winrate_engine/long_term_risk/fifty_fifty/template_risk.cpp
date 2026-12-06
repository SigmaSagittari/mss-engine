#include "algo/winrate_engine/long_term_risk/fifty_fifty/template_risk.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "core/compiler.h"

namespace mss::winrate {

struct TemplateRisk::Workspace {
    struct Events {
        struct Force {
            probability::ObservedBoard::CellId cell;
            signed char value; // 1 为雷，-1 为安。
            bool operator<(const Force &other) const { return cell == other.cell ? value < other.value : cell < other.cell; }
        };
        using Forces = vectorPool<Force>::vector;
        using Blockers = vectorPool<Forces>::vector;
        struct Event { Forces base; Blockers blockers; bool restriction; };
        struct Ranked { Event event; long double ways; int order; };

        vectorPool<Force> forces;
        vectorPool<Forces> blockers;
        vectorPool<long double> values;
        vector<Force> base, assigned;
        vector<signed char> fixed;
        vector<Event> events;
        vector<Ranked> ranked;
        vector<int> signature, group;
        vector<unsigned char> eventMasks;
        vector<probability::ObservedBoard::Delta::Change> changes;
    };

    Grid<unsigned char> eligible;
    vector<TemplateData::Match> bodies;
    Events events;
    Pool diagnosticPool;
    Result unusedDetails; // 只有单格诊断生成分桶明细。
};

MSS_NOINLINE TemplateRisk::Workspace &TemplateRisk::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

void TemplateRisk::Pool::clear() {
    prefix = 0;
    eventLimit = 0;
}

template <typename Force>
long double TemplateRisk::count(Position::State &position, Position::Pool &positions, Pool &pool, const vector<Force> &assigned,
                                vector<int> &signature, vector<probability::ObservedBoard::Delta::Change> &changes) {
    // 同一个 Box 内只需区分强制雷／安的数量，T 格同样可互换。
    signature.resize(assigned.size);
    for (int i = 0; i < (int)assigned.size; ++i)
        signature[i] = 2 * pool.boxes[assigned[i].cell] + (assigned[i].value == 1);
    std::sort(signature.data, signature.data + signature.size);
    unsigned long long hash = 1469598103934665603ULL;
    for (int i = 0; i < (int)signature.size; ++i) hash = (hash ^ signature[i]) * 1099511628211ULL;
    const int *found = pool.countIndex.find(hash);
    const int head = found ? *found : -1;
    for (int i = head; i >= 0; i = pool.counts[i].next) {
        const Pool::Count &count = pool.counts[i];
        if (count.key.count == signature.size &&
            std::equal(signature.data, signature.data + signature.size, pool.keys.span(count.key).begin()))
            return count.ways;
    }

    using Cell = probability::ObservedBoard::CellState;
    const probability::ObservedBoard::Result &board = position.board;
    changes.resize(0);
    for (int i = 0; i < (int)assigned.size; ++i) {
        const Force force = assigned[i];
        const auto [row, col] = board.pos(force.cell);
        changes.push_back({force.cell, board.cells[row][col], force.value == 1 ? Cell::ForcedMine : Cell::ForcedSafe});
    }
    const long double ways = Position().countWays(position, changes, positions);
    vectorPool<int>::vector key = pool.keys.push_back();
    for (int i = 0; i < (int)signature.size; ++i) pool.keys.push_back(key, signature[i]);
    pool.countIndex[hash] = pool.counts.size;
    pool.counts.push_back({key, head, ways});
    return ways;
}

template <typename Events>
bool TemplateRisk::prepareEvent(const TemplateData::Prefix &templates, const TemplateData::Match &match, int direction,
                                bool restriction, int rows, int cols, const vector<long double> &mineRisk,
                                Events &data, typename Events::Event &event) {
    using Force = typename Events::Force;
    using Forces = typename Events::Forces;
    using Offset = TemplateData::Offset;
    vector<Force> &base = data.base;
    vector<signed char> &fixed = data.fixed;
    vectorPool<Force> &forces = data.forces;
    vectorPool<Forces> &blockers = data.blockers;
    TemplateData catalog;
    const vector<TemplateData::Pattern> &patterns = catalog.patterns(templates);
    const vectorPool<Offset> &points = catalog.points(templates);
    const TemplateData::Pattern &pattern = patterns[match.pattern];
    const span<const Offset> tiles(points.span(pattern.points).begin(), (int)pattern.points.count);
    const int half = pattern.half;
    const int coreCount = 2 * half;
    base.resize(0);
    for (int i = 0; i < (int)tiles.size; ++i) {
        const int id = tiles[i].cell(match.anchor, rows, cols);
        if (id < 0 || mineRisk[id] == 1.0L) continue;
        const bool mine = i >= coreCount || ((i >= half) == direction);
        fixed[id] = mine ? 1 : -1;
        base.push_back({id, fixed[id]});
    }
    typename Events::Blockers clauses = blockers.push_back();
    bool possible = true;
    const span<const TemplateData::Blocker> exclusions = restriction
        ? catalog.blockers(templates, match.pattern) : span<const TemplateData::Blocker>{};
    for (const TemplateData::Blocker &blocker : exclusions) {
        const TemplateData::Pattern &childPattern = patterns[blocker.pattern];
        const span<const Offset> child(points.span(childPattern.points).begin(), (int)childPattern.points.count);
        const int childHalf = childPattern.half;
        Forces allMines = forces.push_back();
        bool closed = true;
        const Offset anchor = match.anchor + blocker.offset;
        for (int i = 2 * childHalf; i < (int)child.size; ++i) {
            const int id = child[i].cell(anchor, rows, cols);
            if (id < 0 || mineRisk[id] == 1.0L || fixed[id] == 1) continue;
            if (mineRisk[id] == 0.0L || fixed[id] == -1) { closed = false; break; }
            forces.push_back(allMines, {id, 1});
        }
        if (!closed) forces.pop_back(allMines);
        else if (allMines.count == 0) { possible = false; break; }
        else if (allMines.count == 1) {
            const int id = forces.span(allMines)[0].cell;
            base.push_back({id, -1});
            fixed[id] = -1;
            forces.pop_back(allMines);
        } else {
            // 每条条件要求至少一格安。封口格按格号递增，保留更小的集合即可。
            const Force *first = forces.span(allMines).begin(), *last = first + allMines.count;
            int kept = 0;
            bool covered = false;
            for (Forces clause : blockers.span(clauses)) {
                const Force *other = forces.span(clause).begin(), *end = other + clause.count;
                if (clause.count <= allMines.count) covered |= std::includes(first, last, other, end);
                else if (std::includes(other, end, first, last)) continue;
                blockers.data[clauses.offset + kept++] = clause;
            }
            blockers.data.resize(clauses.offset + kept);
            clauses.count = kept;
            if (covered) forces.pop_back(allMines);
            else blockers.push_back(clauses, allMines);
        }
    }
    for (int i = 0; i < (int)base.size; ++i) fixed[base[i].cell] = 0;
    if (!possible) return false;
    std::sort(base.data, base.data + base.size);
    Forces required = forces.push_back();
    for (int i = 0; i < (int)base.size; ++i) forces.push_back(required, base[i]);
    event = {required, clauses, restriction};
    return true;
}

template <typename Events, typename Count>
void TemplateRisk::evaluate(Events &data, const Count &count, int head, long double ways,
                            vectorPool<long double>::vector output, typename Events::Blockers pending) {
    using Force = typename Events::Force;
    using Forces = typename Events::Forces;
    using Event = typename Events::Event;
    const vectorPool<Force> &forces = data.forces;
    const vectorPool<Forces> &blockers = data.blockers;
    const vector<Event> &events = data.events;
    vector<Force> &assigned = data.assigned;
    vector<signed char> &fixed = data.fixed;
    vectorPool<long double> &values = data.values;

    const bool excluding = pending.count != 0;
    if ((!excluding && head < 0) || ways == 0.0L) {
        for (int k = 0; k < (int)output.count; ++k) values.span(output)[k] = k == 0 ? ways : 0.0L;
        return;
    }
    const Event event = excluding ? Event{blockers.data[pending.offset + --pending.count], {}, false} : events[head--];
    const int length = assigned.size;
    auto undo = [&] {
        for (int i = length; i < (int)assigned.size; ++i) fixed[assigned[i].cell] = 0;
        assigned.resize(length);
    };
    bool possible = true;
    for (const Force &force : forces.span(event.base)) {
        const signed char value = fixed[force.cell];
        if (value == -force.value) {
            possible = false;
            break;
        }
        if (value == 0) {
            fixed[force.cell] = force.value;
            assigned.push_back(force);
        }
    }
    bool certain = possible;
    if (possible) for (Forces clause : blockers.span(event.blockers)) {
        bool safe = false, unknown = false;
        for (const Force &force : forces.span(clause)) {
            safe |= fixed[force.cell] == -1;
            unknown |= fixed[force.cell] == 0;
        }
        if (!safe && !unknown) { possible = false; break; }
        certain &= safe;
    }
    if (!possible) {
        undo();
        evaluate(data, count, head, ways, output, pending);
        return;
    }
    if (certain && (int)assigned.size == length) {
        if (!event.restriction) {
            for (int k = 0; k < (int)output.count; ++k) values.span(output)[k] = 0.0L;
        } else {
            evaluate(data, count, head, ways, output, pending);
            if (output.count == 1) values.span(output)[0] *= 0.5L;
            else {
                for (int k = (int)output.count - 1; k > 0; --k) values.span(output)[k] = values.span(output)[k - 1];
                values.span(output)[0] = 0.0L;
            }
        }
        return;
    }
    const long double joined = (int)assigned.size == length ? ways : count();
    vectorPool<long double>::vector overlap = values.push_back();
    overlap.count = output.count;
    values.data.resize(overlap.offset + overlap.count);
    evaluate(data, count, head, joined, overlap, excluding ? pending : event.blockers);
    undo();
    evaluate(data, count, head, ways, output, pending);
    for (int k = 0; k < (int)output.count; ++k) {
        if (event.restriction && output.count == 1) values.span(output)[k] -= 0.5L * values.span(overlap)[k];
        else {
            values.span(output)[k] -= values.span(overlap)[k];
            if (event.restriction && k > 0) values.span(output)[k] += values.span(overlap)[k - 1];
        }
    }
    values.pop_back(overlap);
}

void TemplateRisk::match(const Position::State &position, const Position::ProbabilityResult &probability,
                         const probability::Probability::Pool &probabilities, int prefix, Pool &pool) {
    if (pool.prefix == prefix) return;
    using Offset = TemplateData::Offset;
    Workspace &workspace = getWorkspace();
    Grid<unsigned char> &eligible = workspace.eligible;
    vector<TemplateData::Match> &bodies = workspace.bodies;
    TemplateData catalog;
    const TemplateData::Prefix &rules = catalog.prefix(prefix);
    const vector<TemplateData::Pattern> &patterns = catalog.patterns(rules);
    const vectorPool<Offset> &points = catalog.points(rules);
    const probability::ObservedBoard::Result &board = position.board;
    const int rows = board.cells.rows(), cols = board.cells.cols(), size = rows * cols;
    eligible.resize(rows, cols, 0);
    pool.prefix = prefix;
    pool.eventLimit = 0;
    pool.mine.resize(size);
    pool.boxes.resize(size);
    pool.compensation.resize(size);
    pool.byCell.resize(size);
    pool.matches.resize(0);
    pool.countIndex.clear();
    pool.counts.resize(0);
    pool.keys.data.resize(0);
    const probability::Structure::Pool::Instances &instances = probabilities.distributions.shapes.instances;
    for (int id = 0; id < size; ++id) {
        pool.mine[id] = probability::Probability().mineProbability(probability.boxes, probabilities, id, board, position.basic, position.structure);
        eligible[0][id] = pool.mine[id] > 0.01L && pool.mine[id] < 0.99L;
        pool.compensation[id] = -1.0L; // 当前盘面尚未查询。
        pool.byCell[id] = {};
        const probability::Structure::Result::CellLocation &where = position.structure.cellLoc[id];
        pool.boxes[id] = size;
        if (where.box >= 0) {
            const probability::Structure::Instance &instance = instances.list[position.structure.instanceIds[where.instanceIndex]];
            pool.boxes[id] = instances.cells.span(instances.boxes.span(instance.boxes)[where.box])[0];
        }
    }
    catalog.scan(rules, eligible, bodies);
    for (int i = 0; i < (int)bodies.size; ++i) {
        const TemplateData::Match &match = bodies[i];
        const TemplateData::Pattern &pattern = patterns[match.pattern];
        const Offset anchor = match.anchor;
        const int half = pattern.half, coreCount = 2 * half;
        const span<const Offset> tiles(points.span(pattern.points).begin(), (int)pattern.points.count);
        long double seal = 1.0L;
        int missing = 0;
        for (int j = coreCount; j < tiles.size; ++j) {
            const int id = tiles[j].cell(anchor, rows, cols);
            if (id < 0 || pool.mine[id] == 1.0L) continue;
            seal *= pool.mine[id];
            if (seal < 0.01L) break;
            ++missing;
        }
        if (seal < 0.01L || half + missing > board.totalMines - position.basic.mineSum) continue;
        if (half >= 4 && position.basic.unknownSum >= 9) {
            int free[2] = {};
            for (int j = 0; j < coreCount; ++j) {
                const Offset point = anchor + tiles[j];
                free[j >= half] += position.basic.marks[point.row][point.col] == probability::Basic::Mark::T;
            }
            if (free[0] >= 4 && free[1] >= 4) continue;
        }
        pool.matches.push_back(match);
    }

    for (int pass = 0; pass < 2; ++pass) {
        for (int i = 0; i < (int)pool.matches.size; ++i) {
            const TemplateData::Match &match = pool.matches[i];
            const TemplateData::Pattern &pattern = patterns[match.pattern];
            const span<const Offset> tiles(points.span(pattern.points).begin(), (int)pattern.points.count);
            for (int slot = 0; slot < tiles.size; ++slot) {
                const int id = tiles[slot].cell(match.anchor, rows, cols);
                if (id < 0 || pool.mine[id] == 1.0L) continue;
                vectorPool<Pool::Link>::vector &links = pool.byCell[id];
                if (pass != 0) pool.links.data[links.offset + links.count] = {i, slot};
                ++links.count;
            }
        }
        if (pass == 0) {
            int length = 0;
            for (int id = 0; id < size; ++id) {
                const int count = pool.byCell[id].count;
                pool.byCell[id].offset = length;
                pool.byCell[id].count = 0;
                length += count;
            }
            pool.links.data.resize(length);
        }
    }
}

template <bool Details, typename Events>
long double TemplateRisk::influence(Position::State &position, Position::Pool &positions,
                                    const Position::ProbabilityResult &probability, probability::ObservedBoard::CellId cell,
                                    Pool &pool, Events &data, Result &details) {
    using Force = typename Events::Force;
    using Event = typename Events::Event;
    using Ranked = typename Events::Ranked;
    using Values = vectorPool<long double>::vector;
    probability::Probability::Pool &probabilities = positions.probabilities;
    if constexpr (Details) {
        details.body = 0.0L;
        details.restrictions.resize(1);
        details.restrictions[0] = 1.0L;
    }
    const long double mine = pool.mine[cell];
    if (mine == 0.0L || mine == 1.0L || pool.matches.size == 0) return 0.0L;
    if constexpr (!Details)
        if (pool.compensation[cell] >= 0.0L) return pool.compensation[cell];

    TemplateData catalog;
    const TemplateData::Prefix &templates = catalog.prefix(pool.prefix);
    const vector<TemplateData::Pattern> &patterns = catalog.patterns(templates);
    const probability::ObservedBoard::Result &board = position.board;
    vector<int> &group = data.group;
    vector<probability::ObservedBoard::Delta::Change> &changes = data.changes;
    group.resize(0);
    group.push_back(cell);
    changes.resize(0);
    changes.push_back({cell, probability::ObservedBoard::CellState::Hidden, probability::ObservedBoard::CellState::ForcedSafe});
    const Position::Delta delta = Position().updateWithDelta(position, changes, positions);
    const vectorPool<long double>::vector boxTail = probabilities.boxProbabilities.push_back();
    const Position::ProbabilityResult safe = Position().analyzeProbability(position, positions, probabilities);
    const long double tolerance = 1e-9L * std::min(mine, 1.0L - mine);
    // 原盘同雷率的新必安格来自条件盘面的 Basic、前沿 Box 或 T 格。
    auto include = [&](probability::ObservedBoard::CellId id) {
        if (id != cell && std::abs(pool.mine[id] - mine) <= tolerance) group.push_back(id);
    };
    position.basic.safeCells(include);
    safe.boxes.frontierCells(probabilities, position.structure, [&](probability::ObservedBoard::CellId id, long double conditionalMine) {
        if (conditionalMine == 0.0L) include(id);
    });
    if (safe.boxes.tCellProbability == 0.0L) position.basic.tCells(include);
    probabilities.boxProbabilities.pop_back(boxTail);
    probabilities.instanceBoxes.pop_back(safe.boxes.instanceBoxes);
    Position().applyDelta(position, delta, positions, true);
    positions.popDelta(delta);

    vector<unsigned char> &eventMasks = data.eventMasks;
    eventMasks.resize(pool.matches.size);
    std::fill_n(eventMasks.data, eventMasks.size, 0);
    for (int i = 0; i < (int)group.size; ++i) for (const Pool::Link &link : pool.links.span(pool.byCell[group[i]])) {
        const int half = patterns[pool.matches[link.match].pattern].half;
        eventMasks[link.match] |= link.slot >= 2 * half ? 12 : (link.slot >= half ? 2 : 1);
    }

    vector<Ranked> &ranked = data.ranked;
    vector<Event> &events = data.events;
    vectorPool<Force> &forces = data.forces;
    vectorPool<long double> &values = data.values;
    vector<Force> &assigned = data.assigned;
    vector<signed char> &fixed = data.fixed;
    ranked.resize(0);
    forces.data.resize(0);
    data.blockers.data.resize(0);
    events.resize(0);
    assigned.resize(0);
    fixed.resize(pool.mine.size);
    std::fill_n(fixed.data, fixed.size, 0);
    vector<int> &signature = data.signature;
    auto countWays = [&] { return count(position, positions, pool, assigned, signature, changes); };
    for (int i = 0; i < (int)eventMasks.size; ++i) for (int direction = 0; direction < 4; ++direction) {
        if (!(eventMasks[i] & (1 << direction))) continue;
        Event event;
        if (!prepareEvent(templates, pool.matches[i], direction % 2, direction >= 2, board.cells.rows(),
                          board.cells.cols(), pool.mine, data, event)) continue;
        for (const Force &force : forces.span(event.base)) {
            fixed[force.cell] = force.value;
            assigned.push_back(force);
        }
        const long double mass = countWays();
        values.data.resize(1);
        evaluate(data, countWays, -1, mass, {0, 1}, event.blockers);
        for (int j = 0; j < (int)assigned.size; ++j) fixed[assigned[j].cell] = 0;
        assigned.resize(0);
        const long double ways = values.data[0];
        if (ways > 0.0L) ranked.push_back({event, ways, (int)ranked.size});
    }
    for (int i = 0; i < (int)ranked.size; ++i) if (!ranked[i].event.restriction) {
        const span<const Force> required(forces.span(ranked[i].event.base).begin(), (int)ranked[i].event.base.count);
        for (int j = 0; j < (int)ranked.size; ++j) if (i != j && !ranked[j].event.restriction) {
            const span<const Force> other(forces.span(ranked[j].event.base).begin(), (int)ranked[j].event.base.count);
            if ((ranked[j].event.base.count < ranked[i].event.base.count || (ranked[j].event.base.count == ranked[i].event.base.count && j < i)) &&
                std::includes(required.begin(), required.end(), other.begin(), other.end())) {
                ranked[i].ways = 0.0L;
                break;
            }
        }
    }
    const int selected = std::min(pool.eventLimit, (int)ranked.size);
    if (selected > 0)
        std::partial_sort(ranked.data, ranked.data + selected, ranked.data + ranked.size, [](const Ranked &a, const Ranked &b) {
            return a.ways == b.ways ? a.order < b.order : a.ways > b.ways;
        });
    int bins = 1;
    for (int i = selected - 1; i >= 0; --i) if (ranked[i].ways > 0.0L) {
        events.push_back(ranked[i].event);
        if constexpr (Details) bins += ranked[i].event.restriction;
    }
    if (events.size == 0) {
        if constexpr (!Details)
            for (int i = 0; i < (int)group.size; ++i) pool.compensation[group[i]] = 0.0L;
        return 0.0L;
    }

    fixed[cell] = 1;
    assigned.push_back({cell, 1});
    const long double rootWays = mine * probability.totalWays;
    Values output;
    output.offset = 0;
    output.count = bins;
    values.data.resize(bins);
    evaluate(data, countWays, (int)events.size - 1, rootWays, output, {0, 0});
    long double loss = values.span(output)[0];
    if constexpr (Details) {
        details.restrictions.resize(bins);
        long double noBody = 0.0L, weight = 1.0L;
        loss = 0.0L;
        for (int k = 0; k < bins; ++k) {
            const long double ways = values.span(output)[k];
            details.restrictions[k] = ways / rootWays;
            noBody += details.restrictions[k];
            loss += weight * ways;
            weight *= 0.5L;
        }
        details.body = 1.0L - noBody;
        // 分桶分别归一化后求和，空本体可能残留末位负数。
        const long double rounding = (bins + 1) * std::numeric_limits<long double>::epsilon();
        if (details.body < 0.0L && details.body >= -rounding) details.body = 0.0L;
    }
    const long double compensation = (rootWays - loss) / probability.totalWays;
    if constexpr (!Details)
        for (int i = 0; i < (int)group.size; ++i) pool.compensation[group[i]] = compensation;
    return compensation;
}

void TemplateRisk::coarse(Position::State &position, Position::Pool &positions, int prefix, Pool &pool,
                          Grid<long double> &result) {
    const Position::ProbabilityResult probability = Position().analyzeProbability(position, positions);
    match(position, probability, positions.probabilities, prefix, pool);
    if (pool.eventLimit != 1) {
        pool.eventLimit = 1;
        std::fill_n(pool.compensation.data, pool.compensation.size, -1.0L);
    }
    const int rows = position.board.cells.rows(), cols = position.board.cells.cols();
    result.resize(rows, cols, 0.0L);
    Workspace &workspace = getWorkspace();
    Workspace::Events &events = workspace.events;
    Result &unusedDetails = workspace.unusedDetails;
    for (int cell = 0; cell < rows * cols; ++cell)
        result[0][cell] = influence<false>(position, positions, probability, cell, pool, events, unusedDetails);
}

void TemplateRisk::score(Position::State &position, Position::Pool &positions, const Config &config,
                         const vector<probability::ObservedBoard::CellId> &requested, Pool &pool, Grid<long double> &result) {
    result.resize(position.board.cells.rows(), position.board.cells.cols(), 0.0L);
    if (requested.size == 0) return;
    const Position::ProbabilityResult probability = Position().analyzeProbability(position, positions);
    match(position, probability, positions.probabilities, config.prefix, pool);
    if (pool.eventLimit != config.eventLimit) {
        pool.eventLimit = config.eventLimit;
        std::fill_n(pool.compensation.data, pool.compensation.size, -1.0L);
    }
    Workspace &workspace = getWorkspace();
    Workspace::Events &events = workspace.events;
    Result &unusedDetails = workspace.unusedDetails;
    for (int i = 0; i < (int)requested.size; ++i) {
        const probability::ObservedBoard::CellId cell = requested[i];
        result[0][cell] = influence<false>(position, positions, probability, cell, pool, events, unusedDetails);
    }
}

void TemplateRisk::analyze(Position::State &position, Position::Pool &positions, probability::ObservedBoard::CellId cell,
                           const Config &config, Result &result) {
    Workspace &workspace = getWorkspace();
    Pool &pool = workspace.diagnosticPool;
    Workspace::Events &events = workspace.events;
    pool.clear();
    const Position::ProbabilityResult probability = Position().analyzeProbability(position, positions);
    match(position, probability, positions.probabilities, config.prefix, pool);
    pool.eventLimit = config.eventLimit;
    result.compensation = influence<true>(position, positions, probability, cell, pool, events, result);
}

} // 命名空间 mss::winrate
