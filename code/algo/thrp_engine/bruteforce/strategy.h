#pragma once

#include "algo/thrp_engine/bruteforce/click_query.h"
#include "core/datastructure/vector.h"

namespace mss {

struct ThrPStrategyResult {
    struct Ratio {
        int numerator;
        int denominator;
        vectorPool<int>::vector won; // 在 winsByExtraClicks 中从 0 次额外点击起计数。
        int discarded;
        int unsearched;
    };

    long double scoreSum;
    std::size_t completed;
    std::size_t won;
    std::size_t queries;
    bool exhausted;
    bool reachedUpperBound;
    vector<Ratio> distribution;
    vectorPool<int> winsByExtraClicks;

    ThrPStrategyResult() : scoreSum(0), completed(0), won(0), queries(0), exhausted(false), reachedUpperBound(false) {}
};

template <int Words> struct ThrPStrategy {
    using Result = ThrPStrategyResult;

    ThrPMove solve(const ThrPGeometry<Words> &geometry, const vector<ThrPLayout<Words>> &layouts, const ThrPView<Words> &root, int spent, const ThrPMove &fixed, int minThrPPercent, bool useCeff,
                  std::size_t queryLimit, Result &result, ThrPObserver<std::size_t> progress = {});

  private:
    struct Candidate;
    struct Win;
    struct Answer;
    struct Cached;
    struct Key;
    struct Hash;
    struct Rewards;
    struct Prepared;
    struct Root;
    struct Expansion;
    struct Node;
    struct Workspace;
    Workspace &getWorkspace();
    struct CeffPoint;
    span<const CeffPoint> ceffTable(const ThrPBoard &board);
    long double ceffScore(span<const CeffPoint> table, int threeBV, int total);
    long double score(const ThrPLayout<Words> &layout, int total, const Rewards &rewards);
    long double compatibleUpper(span<const Candidate> possible, const vector<ThrPLayout<Words>> &layouts, const Rewards &rewards,
                                const vector<std::uint32_t> &conflicts);
    vectorPool<Win>::vector store(vectorPool<Win> &traces, const vector<Win> &wins);
    void findRegions(const ThrPGeometry<Words> &geometry, const vector<ThrPStrategyBoard<Words>> &boards, const ThrPView<Words> &root, vector<ThrPCells<Words>> &regions);
    bool provePair(const ThrPGeometry<Words> &geometry, const vector<ThrPStrategyBoard<Words>> &boards, typename ThrPClickQuery<Words>::Cache &distances,
                   const ThrPView<Words> &start, int startSpent, Candidate a, Candidate b);
    Answer search(const ThrPGeometry<Words> &geometry, const vector<ThrPLayout<Words>> &layouts, const Prepared &prepared,
                  typename ThrPClickQuery<Words>::Cache &distances, FlatHashTable<Key, Cached, Hash> &exact,
                  vectorPool<Win> &traces, const Root &root, Expansion &expansion, const Node &node);
    void summarize(const vector<ThrPLayout<Words>> &layouts, span<const Candidate> initial, span<const Win> wins, Result &result);
};

} // 命名空间 mss
