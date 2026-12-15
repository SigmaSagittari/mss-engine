#pragma once

#include "core/datastructure/dynamic_bitset.h"
#include "game/position.h"

namespace mss {

struct Minefield {
    // count 为盘面格数，0 <= mines < count，first 是盘面内的格号。
    U128 safeSeed(int count, int mines, U128 seed, int first);
    // layout 尺寸为正且已清零，0 <= mines < 格数。布雷后 random 停在整盘洗牌结束处。
    void generate(Grid<char> &layout, int mines, Random &random);

  private:
    struct Workspace;
    Workspace &getWorkspace();
};

struct Game {
    enum class State { Running, Won, Lost };

    // rows 和 cols 为正，0 <= mines < rows * cols。布雷时从 seed 开始试盘，直到首格安全。
    Game(int rows, int cols, int mines, U128 seed, const Position::Config &config);
    // 指定雷图直接开局，首击不重排。
    Game(const Grid<char> &mines, const Position::Config &config);
    // 雷位为 0 或 1，须与可见盘面的尺寸、总雷数、已揭数字及强制标记一致。
    // 从所给盘面开始计击，初始无玩家旗。
    Game(const Grid<char> &mines, const probability::ObservedBoard::Result &board, const Position::Config &config);

    // 恢复进行中的对局。两组位集与盘面等大，flags 标记当前实旗，usedFlags 标记用过的雷位。
    // opens 仅含单开和双击，恢复时不额外计击。
    Game(const Grid<char> &mines, const probability::ObservedBoard::Result &board, const DynamicBitset &flags,
         const DynamicBitset &usedFlags, int opens, const Position::Config &config);

    // 按原尺寸和雷数重开空盘。
    void reset(U128 seed);
    // 以指定雷图和观测重开，计击和实旗清零。复用本局的盘面与计算池存储。
    void reset(const Grid<char> &mines, const probability::ObservedBoard::Result &board);
    void reset(const Grid<char> &mines, const probability::ObservedBoard::Result &board, const DynamicBitset &flags,
               const DynamicBitset &usedFlags, int opens);
    State state() const;
    // 借用当前局面和所属池，允许分析同步推导、确认必雷及更新缓存。临时假设必须在返回前还原。
    // 实际揭格和玩家操作须由 Game 执行。重开后旧池切片失效。
    Position::State &position();
    const Position::State &position() const;
    Position::Pool &positions();
    const DynamicBitset &flags() const;
    // 有效击数，包含每个被双击使用过的旗位各一击。
    int clicks() const;

    // 盘面尚未布雷时调用。first 是随后要首点的格号；布雷后返回实际采用的种子。
    U128 generate(int first);
    // 坐标须在盘面内，x 是列。揭格返回数字，踩雷返回 9，因旗或终局挡住未揭格时返回 -1。
    int play(int x, int y);
    // 格号互异且在盘面内。依次尝试开未揭且无旗的格，每次尝试计一击，遇胜负即停止。
    // 零区展开覆盖相连零格及其邻格，沿途实旗随揭格移除。
    void play(const probability::ObservedBoard::CellId *cells, int count);
    // 格号须在盘面内。插拔旗只改变实旗，不改变有效击数。
    bool flag(probability::ObservedBoard::CellId cell);
    bool unflag(probability::ObservedBoard::CellId cell);
    // 相邻旗数匹配且有格可开时，双击计一击，首次使用的每个邻旗另计一击。
    bool chord(probability::ObservedBoard::CellId cell);
    // 从当前状态开始记录，默认关闭。重开清空历史，保留记录开关。
    void enableUndo();
    // 撤销一次操作，双击的首次用旗和零区展开随原操作一起撤回。无记录时返回 false。
    bool undo();
    bool generated() const;
    // 须已布雷。借用当前雷图，重开或撤销布雷后不再代表原局。
    const Grid<char> &mines() const;
    // 当前局须已布雷，坐标须在盘面内。
    int number(int x, int y) const;
    // 连续揭开必安格，直到需要猜测或对局结束。
    void playUntilNoSafe();

  private:
    struct Workspace;
    Workspace &getWorkspace();
    void resetPosition(bool generated);
    void resetClicks(int cells);
    void reveal(const probability::ObservedBoard::CellId *cells, int count, bool chordClick);

    struct Action {
        mss::size_t firstChange;
        int confirmed; // 揭格前已写回的概率必雷数量。
        int flagCell; // 揭格时为 -1。
        bool generated;
        unsigned char newFlags; // 本次双击追加到 newlyUsed_ 的旗位数。
    };

    bool recording_;
    vector<Action> actions_;
    vector<probability::ObservedBoard::CellId> newlyUsed_;
    struct Revealed {
        probability::ObservedBoard::CellId cell;
        probability::ObservedBoard::CellState previous;
        bool flagged;
    };
    vector<Revealed> revealed_;
    Grid<char> mines_;
    U128 firstCandidate_; // 首次布雷时先试的种子。
    bool generated_;
    State state_;
    Position::Pool positions_;
    Position::State position_;
};

} // 命名空间 mss
