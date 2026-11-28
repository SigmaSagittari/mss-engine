#pragma once

#include "algo/thrp_engine/bruteforce/click_query.h"
#include "core/datastructure/vector.h"

namespace mss {

struct ThrPStrategy {
    struct Result {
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

        Result() : scoreSum(0), completed(0), won(0), queries(0), exhausted(false), reachedUpperBound(false) {}
    };

    ThrPMove solve(const vector<ThrPLayout> &layouts, const ThrPView &root, int spent, const ThrPMove &fixed, int minThrPPercent, bool useCeff,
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
    long double ceffScore(int threeBV, int total);
    long double score(const ThrPLayout &layout, int total, const Rewards &rewards);
    long double compatibleUpper(span<const Candidate> possible, const vector<ThrPLayout> &layouts, const Rewards &rewards,
                                const vector<std::uint32_t> &conflicts);
    vectorPool<Win>::vector store(vectorPool<Win> &traces, const vector<Win> &wins);
    void findRegions(const vector<ThrPStrategyBoard> &boards, const ThrPView &root, vector<ThrPCells> &regions);
    bool provePair(const vector<ThrPStrategyBoard> &boards, ThrPClickQuery::Cache &distances,
                   const ThrPView &start, int startSpent, Candidate a, Candidate b);
    Answer search(const vector<ThrPLayout> &layouts, const Prepared &prepared,
                  ThrPClickQuery::Cache &distances, FlatHashTable<Key, Cached, Hash> &exact,
                  vectorPool<Win> &traces, const Root &root, Expansion &expansion, const Node &node);
    void summarize(const vector<ThrPLayout> &layouts, span<const Candidate> initial, span<const Win> wins, Result &result);
};

} // 命名空间 mss
