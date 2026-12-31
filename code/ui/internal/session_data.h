#pragma once

#include <memory>

#include "algo/winrate_engine/long_term_risk/long_term_risk.h"
#include "algo/zini_engine/board_gen/eff_board_gen.h"
#include "core/algorithm/neighbors.h"
#include "ui/internal/codec.h"

namespace mss::ui {

// 只由计算线程访问。让位期间保留搜索池，复盘评分和翻帧各用自己的对局。
struct SessionData {
    struct Search {
        Position::Pool pool;
        std::unique_ptr<Position::State> position; // 空指针表示尚未开始或已释放。
        void reset();
    };

    struct Analysis {
        Codec::AnalysisState board;
        Search probability, win, thr;
        winrate::LongTermRisk::Pool riskPool;
        Position::CheckError error;
        winrate::AnytimeSearch::Pool anytime;
        thrp::BruteForce::Pool exact;
        WinRate::Result winResult;
        ThrP::Result thrResult;

        Analysis() : board{}, error(Position::CheckError::None) {}
        void invalidate(bool observation, bool candidatesChanged);
    } draft, playSearch;

    struct Finder {
        enum class Status { Searching, Found, Stopped };
        Status status;
        int rows, cols, mines, threads;
        U128 nextSeed;
        zini::EffBoardGen::Progress progress;
        zini::EffBoardGen::Config config;
        zini::EffBoardResult result; // 危险：不预填未命中的数据，命中后写入，仅 Found 时读取。
        Finder(int height, int width, int total, int count, U128 seed, const zini::EffBoardGen::Config &options)
            : status(Status::Searching), rows(height), cols(width), mines(total), threads(count), nextSeed(seed),
              progress{}, config(options) {}
    };
    std::unique_ptr<Finder> finder;

    struct Replay {
        Codec::PlayState stream;
        std::unique_ptr<Game> scoring, browsing;
        vector<Review::Frame> frames;
        int scored, cursor, viewing;
        Replay() : stream{}, scored(0), cursor(0), viewing(0) {}
    } review;

    Codec::PlayState play;
    vector<int> opening; // 仅当前找盘对局持有，不写入分享码。
    std::unique_ptr<Game> game;
    Codec::EditorState editor;
    std::unique_ptr<thrp::NetworkType::Model> model;
    Neighbors neighbors;
    int exploded; // 失败时记录爆炸格，其他时候为 -1。
    vector<int> requested, safe;
    vector<zini::Move> moves;
    DynamicBitset seen;

    // 尚未开局或未设置编辑盘时，相应行列为 0。
    SessionData() : play{}, editor{}, exploded(-1) {}
};

} // 命名空间 mss::ui
