#pragma once

#include <cstdint>

#include "core/datastructure/grid.h"
#include "core/datastructure/vector_pool.h"

namespace mss {

// 按目标效率筛选完整雷图，并在接受时给出可用的零区开局。
struct EffOpening {
    struct Geometry {
        struct Neighbors {
            std::uint16_t cells[8];
            std::uint8_t count;
        };

        vector<Neighbors> adjacent;
        vector<std::uint16_t> rank, byRank;
    };

    struct Config {
        double target;
        int extraClicks;
    };

    struct Result {
        bool accepted;
        bool checkedMinimum;
    };

    // rows、cols 为正，行优先格号须能存入 uint16_t。覆写 geometry，可在同尺寸雷图间复用。
    void prepare(int rows, int cols, Geometry &geometry);
    // mines 每格 0 或 1，geometry 对应该尺寸，target 为有限的正百分数。extraClicks 非零时雷图最多 512 格。
    // 覆写 opening，接受时写最大零区的格号。Result 分别报告是否接受、是否调用 DOM；不借用输入或工作区。
    Result select(const Grid<char> &mines, const Geometry &geometry, const Config &config, vector<int> &opening);

  private:
    struct Cell;
    struct Workspace;
    Workspace &getWorkspace();
    int build(const Grid<char> &mines, const Geometry &geometry, vector<Cell> &cells, vectorPool<int> &zeros,
              vectorPool<int> &boundary, vector<vectorPool<int>::vector> &regions, vectorPool<int>::vector &largest);
    int highest(const std::uint8_t *values, int size);
    int firstAtLeast(const std::uint8_t *data, int size, int score);
    template <bool first> void change(int index, int delta, const std::uint16_t *rank,
                                      vector<std::uint8_t> &priority, vector<std::uint8_t> &upper);
    template <bool first> void reveal(int index, const Geometry &geometry, const vector<Cell> &cells, const vectorPool<int> &boundary,
                                      const vector<vectorPool<int>::vector> &regions, const std::uint16_t *rank,
                                      vector<std::uint8_t> &priority, vector<std::uint8_t> &upper, vector<char> &revealed, int &remaining);
    template <bool first> int simulate(const Geometry &geometry, const vector<Cell> &cells, const vectorPool<int> &boundary,
                                       const vector<vectorPool<int>::vector> &regions, int threeBV, int direction,
                                       vector<std::uint8_t> &priority, vector<std::uint8_t> &upper, vector<char> &revealed);
};

} // 命名空间 mss
