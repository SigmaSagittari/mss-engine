#include "train_data.h"
#include "condition.h"

#include "algo/thrp_engine/dom/dom_solver.h"
#include "algo/thrp_engine/board_gen/eff_board_gen.h"
#include "algo/thrp_engine/base/three_bv.h"
#include "tools/NN_trainer/compatible_layouts.h"

#include <atomic>
#include <memory>
#include <thread>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace mss::dom_sampler {

struct TrainData {
    using Cell = probability::ObservedBoard::CellState;
    static constexpr int minScore = 99, maxScore = 240, scoreCount = maxScore - minScore + 1;

    struct Record {
        // 最后两个字段兼容第一代已生成缓存中的母图统计元数据。新缓存留零。
        unsigned int index, prefix, orderCount, mode, motherDom, motherBv;
        double ways;
        unsigned char order[256];
        Cell cells[256];
        bitMask<4> flags;
        float natural[256];
        // 档 i 表示 ZNT 严格大于 i，且不大于 i + 1。最后一档含所有更高分。
        unsigned int draws[2][scoreCount], mines[2][scoreCount];
    };

    struct Request {
        unsigned int action, cell;
        Cell cells[256];
    };

    struct Snapshot {
        double ways, mineWays, safeWays;
        float natural[256];
    };

    struct Layout {
        bitMask<4> mines;
        unsigned char dom, bv;
    };

    void cache(const std::filesystem::path &roots, const std::filesystem::path &corpus,
               const std::filesystem::path &out, int workers, int index);
    void serve();

  private:
    struct Workspace {
        Position::Pool positions;
        probability::ObservedBoard::Result board;
        Grid<char> layout;
        vector<probability::ObservedBoard::Delta::Change> change;
        vector<probability::ShapeSolver::Assignments> solutions;
        vector<int> freeCells, suffixMin, suffixMax;
        vector<bitMask<4>> endings;

        Workspace() : board(16, 16, 40), layout(16, 16, 0) {}
    };

    Workspace &getWorkspace();
    void probabilities(Position::State &state, Position::Pool &pool, float (&natural)[256]);
    void collect(const Root &root, const std::filesystem::path &path, Record &record);
    Layout label(const Grid<char> &grid);
    void finish(Position::State &state, Position::Pool &positions, vector<bitMask<4>> &endings);
};

static_assert(sizeof(TrainData::Record) == 3872);
static_assert(sizeof(TrainData::Request) == 264 && sizeof(TrainData::Snapshot) == 1048);
static_assert(sizeof(TrainData::Layout) == 40);

MSS_NOINLINE TrainData::Workspace &TrainData::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

void TrainData::probabilities(Position::State &state, Position::Pool &pool, float (&natural)[256]) {
    const Position::ProbabilityResult probability = Position().analyzeProbability(state, pool);
    for (int cell = 0; cell < 256; ++cell)
        natural[cell] = (float)probability::Probability().mineProbability(probability.boxes, pool.probabilities, cell,
                                                                          state.basic, state.structure);
}

TrainData::Layout TrainData::label(const Grid<char> &grid) {
    bitMask<4> mines;
    for (int cell = 0; cell < 256; ++cell)
        if (grid[0][cell]) mines.set(cell);
    const int bv = thrp::ThreeBV().threeBV(grid);

    const int dom = thrp::Dom().minimum(grid, bv);
    assert_(dom > 0 && dom <= bv && bv < 256, "空盘真值超出取值范围");
    return {mines, (unsigned char)dom, (unsigned char)bv};
}

void TrainData::collect(const Root &root, const std::filesystem::path &path, Record &record) {
    Workspace &workspace = getWorkspace();
    Position::Pool &positions = workspace.positions;
    positions.clear();
    Position position;
    Condition condition;
    probability::ObservedBoard::Result &board = workspace.board;
    condition.observe(root, board);
    Position::State state = position.analyze(board, positions, {{probability::ShapeSolver::Config::Order::Auto}});
    Order order;
    condition.order(state, positions, order);
    assert_(root.prefix < order.count, "训练根缺少下一未知格");
    condition.apply(root, order, state.board);
    if (root.prefix) position.rebuild(state, positions);
    record.prefix = root.prefix;
    record.orderCount = order.count;
    record.flags = root.flags;
    record.ways = (double)position.countWays(state, positions);
    for (int cell = 0; cell < 256; ++cell) record.cells[cell] = state.board.cells[0][cell];
    std::copy_n(order.cells, order.count, record.order);
    probabilities(state, positions, record.natural);

    const int next = order.cells[root.prefix];
    record.mode = replayTrainingRoot(root, path, [&](const bitMask<4> &mines, int dom, int bv, unsigned int draw) {
        const int bin = std::min(maxScore, (100 * bv - 1) / dom) - minScore;
        const int half = draw & 1;
        ++record.draws[half][bin];
        record.mines[half][bin] += mines.test(next);
    });
}

void TrainData::cache(const std::filesystem::path &roots, const std::filesystem::path &corpus,
                      const std::filesystem::path &out, int workers, int index) {
    const std::uintmax_t bytes = std::filesystem::file_size(roots);
    assert_(bytes > Root::headerBytes && (bytes - Root::headerBytes) % Root::bytes == 0, "根文件大小无效");
    const int count = (bytes - Root::headerBytes) / Root::bytes;
    assert_(index < count, "训练根序号超出范围");
    const int first = index >= 0 ? index : 0;
    const int amount = index >= 0 ? 1 : count;
    const std::unique_ptr<Root[]> records(new Root[count]);
    Files files;
    std::FILE *input = files.open(roots, "rb");
    files.readRootHeader(input);
    for (int i = 0; i < count; ++i) files.read(input, &records[i], Root::bytes);
    files.close(input);

    const std::unique_ptr<Record[]> features(new Record[amount]{});
    std::atomic<int> next(0), finished(0);
    workers = std::min(workers, amount);
    const std::unique_ptr<std::jthread[]> threads(new std::jthread[workers]);
    for (int worker = 0; worker < workers; ++worker)
        threads[worker] = std::jthread([&] {
            FloatingPoint().initializeThread();
            for (;;) {
                const int k = next.fetch_add(1, std::memory_order_relaxed);
                if (k >= amount) break;
                const int id = k + first;
                char filename[32];
                std::snprintf(filename, sizeof(filename), "root-%08d.bin", id);
                features[k].index = id;
                TrainData().collect(records[id], corpus / filename, features[k]);
                const int done = finished.fetch_add(1, std::memory_order_relaxed) + 1;
                if (done % 128 == 0 || done == amount) {
                    std::printf("cache=%d/%d\n", done, amount);
                    std::fflush(stdout);
                }
            }
        });
    for (int worker = 0; worker < workers; ++worker) threads[worker].join();
    const std::filesystem::path part = out.string() + ".part";
    std::FILE *file = files.open(part, "wb");
    files.write(file, "DOMTRN1\0", 8);
    files.write(file, &amount, sizeof(amount));
    files.write(file, features.get(), sizeof(Record) * amount);
    files.sync(file);
    files.close(file);
    files.publish(part, out);
}

void TrainData::finish(Position::State &state, Position::Pool &positions, vector<bitMask<4>> &endings) {
    Workspace &workspace = getWorkspace();
    endings.resize(0);
    probability::ShapeSolver::AssignmentPool assignments(positions.structure);
    Grid<char> &layout = workspace.layout;
    vector<probability::ShapeSolver::Assignments> &solutions = workspace.solutions;
    vector<int> &freeCells = workspace.freeCells;
    vector<int> &suffixMin = workspace.suffixMin;
    vector<int> &suffixMax = workspace.suffixMax;
    CompatibleLayouts().enumerate(state, positions, assignments, layout, solutions,
                                  freeCells, suffixMin, suffixMax, [&](const Grid<char> &grid) {
        bitMask<4> mines;
        for (int cell = 0; cell < 256; ++cell)
            if (grid[0][cell]) mines.set(cell);
        endings.push_back(mines);
    });
}

void TrainData::serve() {
#ifdef _WIN32
    assert_(_setmode(_fileno(stdin), _O_BINARY) != -1 && _setmode(_fileno(stdout), _O_BINARY) != -1,
            "无法使用二进制生成测试协议");
#endif
    FloatingPoint().initializeThread();
    Workspace &workspace = getWorkspace();
    Position::Pool &positions = workspace.positions;
    vector<probability::ObservedBoard::Delta::Change> &change = workspace.change;
    Grid<char> &layout = workspace.layout;
    probability::ObservedBoard::Result &board = workspace.board;
    vector<bitMask<4>> &endings = workspace.endings;
    change.resize(1);
    Files files;
    Request req;
    while (std::fread(&req, sizeof(req), 1, stdin) == 1) {
        if (req.action == 2) {
            // Python 先查询现有标签，仅把没有已知标签的生成雷图发来评分。
            for (unsigned int i = 0; i < req.cell; ++i) {
                bitMask<4> mines;
                files.read(stdin, &mines, sizeof(mines));
                for (int cell = 0; cell < 256; ++cell) layout[0][cell] = mines.test(cell);
                const Layout result = label(layout);
                files.write(stdout, &result.dom, 1);
                files.write(stdout, &result.bv, 1);
            }
            assert_(std::fflush(stdout) == 0, "生成测试协议写出失败");
            continue;
        }
        positions.clear();
        for (int cell = 0; cell < 256; ++cell) board.cells[0][cell] = req.cells[cell];
        Position position;
        Position::State state = position.analyze(board, positions, {{probability::ShapeSolver::Config::Order::Auto}});
        const long double ways = position.countWays(state, positions);
        assert_(ways > 0, "生成测试提交了不相容的前缀");
        if (req.action == 1) {
            assert_(ways < Condition::exactBelow, "精确接管超过枚举上限");
            finish(state, positions, endings);
            const unsigned int count = endings.size;
            assert_(count == ways, "末端枚举计数不一致");
            files.write(stdout, &count, sizeof(count));
            files.write(stdout, endings.data, count * sizeof(bitMask<4>));
        } else {
            assert_(req.action == 0 && req.cell < 256, "未知生成测试指令");
            Snapshot snap{(double)ways, 0, 0, {}};
            if (ways >= Condition::exactBelow) {
                probabilities(state, positions, snap.natural);
                change[0] = {(int)req.cell, Cell::Hidden, Cell::ForcedMine};
                snap.mineWays = (double)position.countWays(state, change, positions);
                change[0].next = Cell::ForcedSafe;
                snap.safeWays = (double)position.countWays(state, change, positions);
                assert_(snap.mineWays > 0 || snap.safeWays > 0, "下一格没有相容赋值");
            }
            files.write(stdout, &snap, sizeof(snap));
        }
        assert_(std::fflush(stdout) == 0, "生成测试协议写出失败");
    }
    assert_(std::feof(stdin), "生成测试协议未完整读出");
}

void writeTrainCache(const std::filesystem::path &roots, const std::filesystem::path &corpus,
                     const std::filesystem::path &out, int workers, int index) {
    TrainData().cache(roots, corpus, out, workers, index);
}

void writeTrainReference(const std::filesystem::path &roots, const std::filesystem::path &corpus,
                         const std::filesystem::path &out, int index) {
    Files files;
    Root root;
    std::FILE *file = files.open(roots, "rb");
    files.readRootHeader(file);
    assert_(std::fseek(file, Root::headerBytes + (long)Root::bytes * index, SEEK_SET) == 0, "无法定位训练参考根");
    files.read(file, &root, Root::bytes);
    files.close(file);
    char filename[32];
    std::snprintf(filename, sizeof(filename), "root-%08d.bin", index);
    std::FILE *target = files.open(out, "wb");
    replayTrainingRoot(root, corpus / filename, [&](const bitMask<4> &mines, int dom, int bv, unsigned int) {
        const unsigned char labels[2]{(unsigned char)dom, (unsigned char)bv};
        files.write(target, &mines, sizeof(mines));
        files.write(target, labels, sizeof(labels));
    });
    files.close(target);
}

void serveGenerationTest() {
    TrainData().serve();
}

} // 命名空间 mss::dom_sampler

