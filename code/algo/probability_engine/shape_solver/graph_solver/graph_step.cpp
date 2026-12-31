#include "algo/probability_engine/shape_solver/graph_solver/graph_step.h"

#include <algorithm>
#include <limits>

#include "core/algorithm/rng.h"
#include "core/compiler.h"
#include "core/datastructure/dynamic_bitset.h"
#include "core/datastructure/flat_hashtable.h"
#include "core/datastructure/hash.h"

namespace mss::probability {

// 每个未闭合数字占四位。分配过的槽位决定状态字宽，闭合时清零，下一步才能复用。
struct ShapeSolverGraphStep::Sequence {
    struct Constraint {
        int sum, remaining, slot; // 首个 Box 尚未处理时 slot 为 -1。
    };
    struct Link {
        int constraint, next;
    };
    struct Check {
        int slot, sum, remaining;
    };
    struct Mask {
        unsigned long long increment, keep;
    };

    vector<int> heads, freeSlots;
    vector<Constraint> constraints;
    vector<Link> links;
    vector<unsigned long long> current;
    int slots, states;

    // 连续槽位可能只有高位变化。选桶时混合两个字，键的相等判断仍比较全部 128 位。
    struct StateHash {
        unsigned long long operator()(const U128 &key) const { return splitmix64(splitmix64(key.lo) ^ key.hi); }
    };
    // 单步转移用的缓冲和索引，每步开始时只清理本次要用的部分。
    struct Transition {
        vector<Check> checks;
        vector<Mask> masks;
        vector<unsigned long long> next;
        FlatHashTable<unsigned long long, int> single;
        FlatHashTable<U128, int, StateHash> wide;
    } transition;

    Sequence() : slots(0), states(1) {}
};

struct ShapeSolverGraphStep::Workspace {
    struct Clue {
        int remaining, used, limit, width;
        int extra; // 本次试排分给该数字的格数，试排结束后清零。
        bool dirty, changed;

        Clue(const Sequence::Constraint &clue)
            : remaining(clue.remaining), used(0), limit(std::min(clue.sum, clue.remaining - clue.sum)),
              width(1), extra(0), dirty(true), changed(false) {}

        // 已处理部分的雷数可取值个数，受两侧容量、总雷数和总安全格数共同限制。
        int widthAfter(int count) const {
            return 1 + std::min(limit, std::min(remaining - count, used + count));
        }

        void place(int count) {
            width = widthAfter(count);
            remaining -= count;
            used += count;
        }
    };

    struct Score {
        double ratio; // 受影响数字的取值个数乘积，试排后与试排前的比值。
        int delta, closed, shared, count;

        bool better(const Score &other) const {
            if (ratio != other.ratio) return ratio < other.ratio;
            if (delta != other.delta) return delta < other.delta;
            if (closed != other.closed) return closed > other.closed;
            if (shared != other.shared) return shared > other.shared;
            return count < other.count;
        }
    };

    struct Evaluation {
        double before, after;
        int opened, closed, shared;

        Evaluation() : before(1), after(1), opened(0), closed(0), shared(0) {}
    };

    vector<Clue> clues;
    vector<Score> scores;
    vector<int> touched;
    vector<char> placed;
    Sequence sequence;

    struct Scan {
        DynamicBitset first;
        vector<Structure::BoxId> owner, candidate;
    } scan;
};

MSS_NOINLINE ShapeSolverGraphStep::Workspace &ShapeSolverGraphStep::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

// 每轮先选一条数字约束，再逐个排入它剩下的 Box。同分时保留原顺序。
void ShapeSolverGraphStep::makeOrder(const Structure::Shape &shape, const Structure::Pool::Shapes &shapes, ShapeSolverType::Boxes boxes, const Sequence &sequence, vector<Structure::BoxId> &order) {
    using Clue = Workspace::Clue;
    using Score = Workspace::Score;
    using Evaluation = Workspace::Evaluation;

    Workspace &workspace = getWorkspace();
    vector<Clue> &clueBuffer = workspace.clues;
    vector<Score> &scoreBuffer = workspace.scores;
    vector<int> &touched = workspace.touched;
    vector<char> &placed = workspace.placed;
    const int clueCount = (int)sequence.constraints.size;
    // 危险：为免预填整表，扩容前丢弃旧长度。每个数字首次比较前必先评分，touched 只读本轮写入的前缀。
    clueBuffer.clear();
    scoreBuffer.clear();
    touched.clear();
    placed.clear();
    clueBuffer.resize(clueCount);
    scoreBuffer.resize(clueCount);
    touched.resize(clueCount);
    placed.resize(boxes.size);
    Clue *clues = clueBuffer.data;
    Score *scores = scoreBuffer.data;
    const int *heads = sequence.heads.data;
    const Sequence::Link *links = sequence.links.data;
    const Structure::Shape::Constraint *records = shapes.constraints.span(shape.constraints).begin();
    std::fill(placed.data, placed.data + boxes.size, 0);
    for (int i = 0; i < clueCount; ++i) clues[i] = Clue(sequence.constraints[i]);

    auto include = [](Evaluation &value, const Clue &clue, int amount) {
        value.before *= clue.width;
        value.after *= clue.widthAfter(amount);
        value.opened += !clue.used && amount < clue.remaining;
        value.closed += clue.used && amount == clue.remaining;
        value.shared += clue.used != 0;
    };
    auto score = [](const Evaluation &value, int count) {
        return Score{value.after / value.before, value.opened - value.closed, value.closed, value.shared, count};
    };
    auto boxScore = [&](Structure::BoxId box) {
        Evaluation value;
        for (int link = heads[box]; link >= 0; link = links[link].next)
            include(value, clues[links[link].constraint], (int)boxes[box].count);
        return score(value, 1);
    };
    order.clear();
    while (order.size < boxes.size) {
        int target = -1;
        for (int candidateId = 0; candidateId < clueCount; ++candidateId) {
            if (!clues[candidateId].remaining) continue;
            if (clues[candidateId].dirty) {
                int touchedCount = 0, count = 0;
                for (Structure::BoxId box : shapes.boxIds.span(records[candidateId].boxIds)) {
                    if (placed[box]) continue;
                    ++count;
                    for (int link = heads[box]; link >= 0; link = links[link].next) {
                        const int id = links[link].constraint;
                        if (!clues[id].extra) touched[touchedCount++] = id;
                        clues[id].extra += (int)boxes[box].count;
                    }
                }
                Evaluation value;
                for (int k = 0; k < touchedCount; ++k) {
                    Clue &clue = clues[touched[k]];
                    include(value, clue, clue.extra);
                    clue.extra = 0;
                }
                scores[candidateId] = score(value, count);
                clues[candidateId].dirty = false;
            }
            if (target < 0 || scores[candidateId].better(scores[target])) target = candidateId;
        }

        // 数字至多有八个邻格。单个 Box 对每个关联数字只贡献一次。
        Structure::BoxId group[8];
        int length = 0, changed = 0;
        for (Structure::BoxId box : shapes.boxIds.span(records[target].boxIds))
            if (!placed[box]) group[length++] = box;
        while (length) {
            int best = 0;
            if (length > 1) {
                Score minimum = boxScore(group[0]);
                for (int k = 1; k < length; ++k) {
                    const Score candidate = boxScore(group[k]);
                    if (candidate.better(minimum)) {
                        best = k;
                        minimum = candidate;
                    }
                }
            }
            const Structure::BoxId box = group[best];
            for (int k = best + 1; k < length; ++k) group[k - 1] = group[k];
            --length;
            order.push_back(box);
            placed[box] = 1;
            const int amount = (int)boxes[box].count;
            for (int link = heads[box]; link >= 0; link = links[link].next) {
                const int id = links[link].constraint;
                Clue &clue = clues[id];
                clue.place(amount);
                if (!clue.changed) {
                    touched[changed++] = id;
                    clue.changed = true;
                }
            }
        }

        // 候选若失去 Box，自身就发生了变化。否则只有与变化数字共享未排 Box 才会变分。
        for (int k = 0; k < changed; ++k) {
            const int id = touched[k];
            clues[id].changed = false;
            if (!clues[id].remaining) continue;
            for (Structure::BoxId box : shapes.boxIds.span(records[id].boxIds)) {
                if (placed[box]) continue;
                for (int link = heads[box]; link >= 0; link = links[link].next)
                    clues[links[link].constraint].dirty = true;
            }
        }
    }
}

// 各数字的可能雷数个数相乘，给出该步状态数的上界。按各步上界之和选序，同分保留先试的顺序。
void ShapeSolverGraphStep::compareScans(const Structure::Pool::Instances &instances, ShapeSolverType::Boxes boxes, const Sequence &sequence, vector<Structure::BoxId> &order) {
    using Clue = Workspace::Clue;
    Workspace &workspace = getWorkspace();
    vector<Clue> &clueBuffer = workspace.clues;
    DynamicBitset &first = workspace.scan.first;
    vector<Structure::BoxId> &owner = workspace.scan.owner;
    vector<Structure::BoxId> &candidate = workspace.scan.candidate;
    const int clueCount = (int)sequence.constraints.size;
    const int *heads = sequence.heads.data;
    const Sequence::Link *links = sequence.links.data;
    clueBuffer.clear();
    clueBuffer.resize(clueCount);
    Clue *clues = clueBuffer.data;
    auto estimate = [&](const vector<Structure::BoxId> &path, double bound) {
        for (int i = 0; i < clueCount; ++i) clues[i] = Clue(sequence.constraints[i]);
        double states = 1, total = 0;
        for (int step = 0; step < boxes.size; ++step) {
            const Structure::BoxId box = path[step];
            const int amount = (int)boxes[box].count;
            for (int link = heads[box]; link >= 0; link = links[link].next) {
                Clue &clue = clues[links[link].constraint];
                const int before = clue.width;
                clue.place(amount);
                if (clue.width != before) states = states / before * clue.width;
            }
            total += states;
            if (total >= bound) break;
        }
        return total;
    };

    const int rows = instances.rows(), cols = instances.cols();
    const int area = rows * cols;
    first.resize(area);
    // 危险：只写各 Box 首格的归属，按位集读取本次已写的位置。扩容前丢弃旧长度。
    owner.clear();
    owner.resize(area);
    double best = estimate(order, std::numeric_limits<double>::infinity());
    // 每个 Box 只在首次遇到它的格子上置位。先从左到右扫列，再从上到下扫行。
    for (bool byColumn : {true, false}) {
        first.clear();
        for (Structure::BoxId box = 0; box < boxes.size; ++box) {
            int key = area;
            for (Structure::CellId cell : instances.cells.span(boxes[box]))
                key = std::min(key, byColumn ? cell % cols * rows + cell / cols : cell);
            owner[key] = box;
            first.set(key);
        }
        candidate.clear();
        first.forEachSetBit([&](int key) { candidate.push_back(owner[key]); });
        const double cost = estimate(candidate, best);
        if (cost < best) {
            best = cost;
            order = candidate;
        }
    }
}

ShapeSolverGraphStep::Sequence &ShapeSolverGraphStep::prepareSteps(const Structure::Shape &shape, const Structure::Pool &pool, ShapeSolverType::Boxes boxes, vector<Structure::BoxId> &order) {
    const Structure::Pool::Shapes &shapes = pool.shapes;
    Workspace &workspace = getWorkspace();
    Sequence &sequence = workspace.sequence;
    sequence.heads.resize(boxes.size);
    std::fill(sequence.heads.data, sequence.heads.data + boxes.size, -1);
    sequence.constraints.clear();
    sequence.links.clear();
    for (const Structure::Shape::Constraint &clue : shapes.constraints.span(shape.constraints)) {
        const int id = (int)sequence.constraints.size;
        int remaining = 0;
        for (Structure::BoxId box : shapes.boxIds.span(clue.boxIds)) {
            remaining += (int)boxes[box].count;
            sequence.links.push_back({id, sequence.heads[box]});
            sequence.heads[box] = (int)sequence.links.size - 1;
        }
        sequence.constraints.push_back({clue.sum, remaining, -1});
    }
    makeOrder(shape, shapes, boxes, sequence, order);
    constexpr int scanThreshold = 60;
    if (boxes.size >= scanThreshold) compareScans(pool.instances, boxes, sequence, order);
    sequence.freeSlots.clear();
    sequence.slots = 0;
    sequence.states = 1;
    sequence.current.clear();
    return sequence;
}

template <bool Cancellable>
int ShapeSolverGraphStep::makeStep(Sequence &sequence, Structure::BoxId box, int boxSize, int maxMines, vector<Edge> &edges, Cancellation *task) {
    Sequence::Transition &transition = sequence.transition;
    vector<Sequence::Mask> &masks = transition.masks;
    vector<Sequence::Check> &checks = transition.checks;
    const int oldWidth = (sequence.slots + 15) / 16;
    int minMines = 0;
    checks.clear();
    for (int link = sequence.heads[box]; link >= 0; link = sequence.links[link].next) {
        Sequence::Constraint &clue = sequence.constraints[sequence.links[link].constraint];
        clue.remaining -= boxSize;
        if (clue.slot < 0) {
            // 整条约束只有当前 Box，雷数已经确定，无需占用跨步槽位。
            if (!clue.remaining) {
                minMines = std::max(minMines, clue.sum);
                maxMines = std::min(maxMines, clue.sum);
                continue;
            }
            if (sequence.freeSlots.size) clue.slot = sequence.freeSlots[--sequence.freeSlots.size];
            else clue.slot = sequence.slots++;
        }
        checks.push_back({clue.slot, clue.sum, clue.remaining});
    }
    const int width = (sequence.slots + 15) / 16;
    masks.resize(width);
    for (int i = 0; i < width; ++i) masks[i] = {0, ~0ULL};
    for (int i = 0; i < (int)checks.size; ++i) {
        const Sequence::Check &check = checks[i];
        Sequence::Mask &mask = masks[check.slot / 16];
        const int shift = (check.slot % 16) * 4;
        if (check.remaining) mask.increment |= 1ULL << shift;
        else {
            mask.keep &= ~(15ULL << shift);
            sequence.freeSlots.push_back(check.slot);
        }
    }

    const vector<unsigned long long> &current = sequence.current;
    vector<unsigned long long> &next = transition.next;
    next.clear();
    if (width == 1) transition.single.clear();
    if (width >= 2) transition.wide.clear();
    int states = 0;
    for (int from = 0; from < sequence.states; ++from) {
        // 一个状态至多枚举九种雷数。按状态检查，单步即使有大量分支也能及时停止。
        if constexpr (Cancellable)
            if (!(from & 1023) && !task->running()) return 0;
        const mss::size_t base = (mss::size_t)from * oldWidth;
        int lo = minMines, hi = maxMines;
        for (int i = 0; i < (int)checks.size; ++i) {
            const Sequence::Check &check = checks[i];
            const int word = check.slot / 16;
            const int shift = (check.slot % 16) * 4;
            const int placed = word < oldWidth ? (int)((current[base + word] >> shift) & 15) : 0;
            const int need = check.sum - placed;
            lo = std::max(lo, need - check.remaining);
            hi = std::min(hi, need);
        }
        if (lo > hi) continue;
        if (!width) {
            // 没有跨步约束时，所有合法分支都到达同一个空状态。
            states = 1;
            for (int mines = lo; mines <= hi; ++mines) edges.push_back({from, 0, mines});
            continue;
        }
        const unsigned long long low = oldWidth ? current[base] & masks[0].keep : 0;
        if (width == 1) {
            for (int mines = lo; mines <= hi; ++mines) {
                const unsigned long long word = low + masks[0].increment * mines;
                int &id = transition.single[word];
                if (!id) {
                    id = ++states;
                    next.push_back(word);
                }
                edges.push_back({from, id - 1, mines});
            }
            continue;
        }
        if (width == 2) {
            const unsigned long long high = oldWidth >= 2 ? current[base + 1] & masks[1].keep : 0;
            for (int mines = lo; mines <= hi; ++mines) {
                const U128 key(low + masks[0].increment * mines, high + masks[1].increment * mines);
                int &id = transition.wide[key];
                if (!id) {
                    id = ++states;
                    next.push_back(key.lo);
                    next.push_back(key.hi);
                }
                edges.push_back({from, id - 1, mines});
            }
            continue;
        }
        for (int mines = lo; mines <= hi; ++mines) {
            const mss::size_t start = next.size;
            U128Hasher hash;
            for (int i = 0; i < width; ++i) {
                // 每个数字至多有八个邻格，四位相加不会向相邻槽进位。
                const unsigned long long old = i < oldWidth ? current[base + i] : 0;
                const unsigned long long word = (old & masks[i].keep) + masks[i].increment * mines;
                next.push_back(word);
                hash.mix(word);
            }
            int &id = transition.wide[hash.finalize()];
            if (!id) id = ++states;
            else next.size = start;
            edges.push_back({from, id - 1, mines});
        }
    }
    sequence.states = states;
    sequence.current.swap(transition.next);
    return states;
}

template int ShapeSolverGraphStep::makeStep<true>(Sequence &, Structure::BoxId, int, int, vector<Edge> &, Cancellation *);
template int ShapeSolverGraphStep::makeStep<false>(Sequence &, Structure::BoxId, int, int, vector<Edge> &, Cancellation *);

} // 命名空间 mss::probability
