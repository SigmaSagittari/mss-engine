#pragma once

#include <deque>

#include "game/position.h"

namespace mss::winrate {

// 同一局面同时保留的招法各用一个槽，另一个槽供正在试算的招。
// 同一槽在不同局面间连续追加。落选只会发生在本局面，因而总能从槽尾整招撤回。
struct AnytimeTree {
    struct Move;
    struct Branch {
        Position::Delta delta;
        long double chance, value;
        int digit, knownSafe;
        vectorPool<Move>::vector children;
        bool finished;
    };
    struct Move {
        probability::ObservedBoard::CellId cell;
        long double value, progressMultiplier;
        int slot;
        vectorPool<Branch>::vector outcomes; // 本槽内的数字分支，顺序与观测概率排序一致。
        int generation, firstProbability; // 只在本轮及下一轮可读，之后按增量重算。
        int expandedDepth;
        bool finished;
        int terminalDigit; // 终局时安全揭开的数字。余下至多一个安全格或全部雷位已定，数字唯一。

        Move(probability::ObservedBoard::CellId cell, int slot)
            : cell(cell), value(0.0L), progressMultiplier(1.0L), slot(slot), outcomes{},
              generation(0), firstProbability(0), expandedDepth(0), finished(false), terminalDigit(-1) {}
    };

    struct Layer {
        probability::Probability::Pool probabilities;
        vector<Position::ProbabilityResult> results;

        Layer(probability::ShapeSolver::DistributionPool &distributions) : probabilities(distributions) {}
        void clear() {
            probabilities.clear();
            results.clear();
        }
    };
    struct Slot {
        Position::DeltaPool deltas;
        vectorPool<Branch> branches;
        Layer even, odd;

        Slot(probability::ShapeSolver::DistributionPool &distributions) : even(distributions), odd(distributions) {}
        void retain(Move &move, const Position::Delta &delta, const Position::ProbabilityResult &child,
                    long double chance, long double value, int digit, int knownSafe) {
            layer(move.generation).results.push_back(child);
            branches.push_back(move.outcomes, {delta, chance, value, digit, knownSafe, {}, false});
        }
        Layer &layer(int generation) { return generation % 2 ? odd : even; }
    };

    vectorPool<Move> moves;
    std::deque<Slot> slots; // 按同时竞争的招法数增长，不随搜索深度增加。
    int generation;

    AnytimeTree() : generation(0) {}
    void clear();
    // 每轮只在首次进入时换层，暂停恢复沿用同一层。
    void nextLayer();
    Slot &begin(Move &move, probability::ShapeSolver::DistributionPool &distributions);
    void discard(const Move &move);
    vectorPool<Move>::vector append(const vector<Move> &selected, int depth);
};

} // 命名空间 mss::winrate
