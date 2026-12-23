#include "condition.h"
#include "train_data.h"

#include "tools/NN_trainer/compatible_layouts.h"
#include "algo/thrp_engine/dom/dom_solver.h"
#include "algo/thrp_engine/board_gen/eff_board_gen.h"
#include "algo/thrp_engine/base/three_bv.h"
#include "core/compiler.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <limits>
#include <memory>
#include <random>
#include <thread>

namespace mss::dom_sampler {

struct DomSamples {
    struct Header {
        char magic[8];
        U128 root, seed, layouts, labels;
        double ways;
        unsigned int count, mode, enumLimit, draws;
    };

    struct Workspace {
        Grid<char> layout;
        probability::ObservedBoard::Result observed;
        Position::Pool positions;
        vector<probability::ShapeSolver::Assignments> solutions;
        vector<int> freeCells, suffixMin, suffixMax;
        vector<unsigned char> labels;
        std::random_device random;

        Workspace() : layout(16, 16, 0), observed(16, 16, 40) {}
    };

    MSS_NOINLINE Workspace &getWorkspace() {
        static thread_local Workspace workspace;
        return workspace;
    }

    U128 rootHash(const Root &root) {
        U128Hasher hash;
        // 零前缀与旧根条件相同，可直接复用已保存的标签和随机种子。
        hash.mixBytes(&root, Root::maskBytes);
        if (root.prefix) {
            hash.mixBytes(Root::header, Root::headerBytes);
            hash.mix(root.prefix);
        }
        return hash.finalize();
    }

    Root readRoot(std::FILE *file, int index) {
        const long long offset = Root::headerBytes + (long long)index * Root::bytes;
#ifdef _WIN32
        assert_(_fseeki64(file, offset, SEEK_SET) == 0, "无法定位根记录");
#else
        assert_(fseeko(file, offset, SEEK_SET) == 0, "无法定位根记录");
#endif
        Root root;
        Files().read(file, &root, Root::bytes);
        assert_(root.mines.popcount() == 40 && !root.mines.test(0) && root.revealed.test(0) &&
                !(root.revealed & root.mines).any() && !(root.revealed & root.flags).any(),
                "根记录不是首格安全的 16×16、40 雷公开盘面");
        assert_(root.prefix <= 256 - root.revealed.popcount(), "前缀长度超过原始隐藏格数");
        return root;
    }

    template <bool trackLayouts = true, typename Emit>
    void generate(const Root &root, Header &header, const Emit &emit) {
        Workspace &workspace = getWorkspace();
        Grid<char> &layout = workspace.layout;
        probability::ObservedBoard::Result &board = workspace.observed;
        Position::Pool &positions = workspace.positions;
        vector<probability::ShapeSolver::Assignments> &solutions = workspace.solutions;
        vector<int> &freeCells = workspace.freeCells;
        vector<int> &suffixMin = workspace.suffixMin;
        vector<int> &suffixMax = workspace.suffixMax;
        positions.clear();
        Condition condition;
        condition.observe(root, board);
        Position solver;
        Position::State state = solver.analyze(board, positions, {{probability::ShapeSolver::Config::Order::Auto}});
        if (root.prefix) {
            Order order;
            condition.order(state, positions, order);
            assert_(root.prefix <= order.count, "前缀长度超过 Order 长度");
            condition.apply(root, order, state.board);
            solver.rebuild(state, positions);
        }
        const long double ways = Position().countWays(state, positions);
        assert_(ways > 0 && std::isfinite(ways), "根没有有效的相容图计数");
        const bool enumerate = ways <= header.enumLimit;
        header.ways = (double)ways;
        header.mode = enumerate ? 0 : 1;
        header.count = 0;
        [[maybe_unused]] U128Hasher digest;
        const auto send = [&](const Grid<char> &grid) {
            bitMask<4> mines;
            for (int cell = 0; cell < 256; ++cell) if (grid[0][cell]) mines.set(cell);
            if constexpr (trackLayouts) digest.mixBytes(&mines, sizeof(mines));
            emit(grid, mines);
            ++header.count;
        };
        probability::ShapeSolver::AssignmentPool assignments(positions.structure);
        if (enumerate) {
            CompatibleLayouts().enumerate(state, positions, assignments, layout, solutions,
                                          freeCells, suffixMin, suffixMax, send);
            assert_(header.count == (unsigned int)std::round(ways), "相容图枚举数量与组合计数不符");
        } else {
            Random random(header.seed.lo, header.seed.hi);
            for (unsigned int i = 0; i < header.draws; ++i) {
                const U128 seed{random.next(), random.next()};
                probability::Probability().sampleMineBoard(state.board, state.basic, state.structure, assignments, seed, layout);
                send(layout);
            }
        }
        if constexpr (trackLayouts) header.layouts = digest.finalize();
    }

    std::filesystem::path pathFor(const std::filesystem::path &out, int index) {
        char name[32];
        std::snprintf(name, sizeof(name), "root-%08d.bin", index);
        return out / name;
    }

    Header readLabels(const std::filesystem::path &path, const Root &root, vector<unsigned char> &labels) {
        Files files;
        std::FILE *file = files.open(path, "rb");
        Header header{};
        files.read(file, &header, sizeof(header));
        assert_(std::memcmp(header.magic, "DOMDATA1", 8) == 0 && header.root == rootHash(root) && header.count > 0 &&
                header.mode <= 1 && header.draws > 0 && std::isfinite(header.ways) && header.ways >= 1 &&
                header.count == (header.mode ? header.draws : header.ways) &&
                std::filesystem::file_size(path) == sizeof(header) + 2ULL * header.count,
                "真值文件头或根身份无效 " + path.string());
        labels.resize(2LL * header.count);
        files.read(file, labels.data, labels.size);
        files.close(file);
        U128Hasher digest;
        digest.mixBytes(labels.data, labels.size);
        assert_(digest.finalize() == header.labels, "DOM 与 3BV 标签摘要不匹配 " + path.string());
        return header;
    }

    bool sample(const std::filesystem::path &path, const Root &root, int enumLimit, int draws) {
        Workspace &workspace = getWorkspace();
        vector<unsigned char> &labels = workspace.labels;
        if (std::filesystem::exists(path)) {
            const Header stored = readLabels(path, root, labels);
            assert_(stored.enumLimit == (unsigned int)enumLimit && stored.draws == (unsigned int)draws,
                    "续跑配置与已有真值不符 " + path.string());
            return false;
        }
        Header header{{'D','O','M','D','A','T','A','1'}, rootHash(root), {}, {}, {}, 0, 0, 0,
                      (unsigned int)enumLimit, (unsigned int)draws};
        std::random_device &random = workspace.random;
        header.seed = {(unsigned long long)random() << 32 | random(), (unsigned long long)random() << 32 | random()};
        labels.clear();
    
    
        generate(root, header, [&](const Grid<char> &layout, const bitMask<4> &) {
            const int bv = thrp::ThreeBV().threeBV(layout);
            const int dom = thrp::Dom().minimum(layout, bv);
            assert_(dom > 0 && dom <= bv && bv < 256, "空盘 DOM 或 3BV 超出中级取值范围");
            labels.push_back(dom);
            labels.push_back(bv);
        });
        U128Hasher digest;
        digest.mixBytes(labels.data, labels.size);
        header.labels = digest.finalize();
        Files files;
        const std::filesystem::path part = path.string() + ".part";
        std::FILE *file = files.open(part, "wb");
        files.write(file, &header, sizeof(header));
        files.write(file, labels.data, labels.size);
        files.sync(file);
        files.close(file);
        files.publish(part, path);
        return true;
    }

    void replay(const Root &root, const std::filesystem::path &source, const std::filesystem::path &out) {
        if (out.has_parent_path()) std::filesystem::create_directories(out.parent_path());
        const Files::Lock lock(out.string() + ".lock");
        assert_(!std::filesystem::exists(out), "回放输出已存在");
        Workspace &workspace = getWorkspace();
        vector<unsigned char> &labels = workspace.labels;
        const Header expected = readLabels(source, root, labels);
        Header actual = expected;
        Files files;
        const std::filesystem::path part = out.string() + ".part";
        std::FILE *file = files.open(part, "wb");
        generate(root, actual, [&](const Grid<char> &, const bitMask<4> &mines) {
            files.write(file, &mines, sizeof(mines));
        });
        assert_(actual.count == expected.count && actual.mode == expected.mode && actual.layouts == expected.layouts,
                "布局回放摘要与真值不符，须使用相同的条件采样版本和浮点语义");
        files.sync(file);
        files.close(file);
        files.publish(part, out);
        std::printf("replayed=%u mode=%s\n", actual.count, actual.mode ? "mc" : "enum");
    }
};

static_assert(sizeof(DomSamples::Header) == 96);

int replayTrainingRoot(const Root &root, const std::filesystem::path &source,
                       const std::function<void(const bitMask<4> &, int, int, unsigned int)> &visit) {
    DomSamples operation;
    DomSamples::Workspace &workspace = operation.getWorkspace();
    vector<unsigned char> &labels = workspace.labels;
    Files files;
    std::FILE *file = files.open(source, "rb");
    DomSamples::Header header;
    files.read(file, &header, sizeof(header));
    labels.resize(2LL * header.count);
    files.read(file, labels.data, labels.size);
    files.close(file);
    operation.generate<false>(root, header, [&](const Grid<char> &, const bitMask<4> &mines) {
        const mss::size_t offset = 2LL * header.count;
        visit(mines, labels[offset], labels[offset + 1], header.count);
    });
    return header.mode;
}

void sampleDom(const std::filesystem::path &roots, const std::filesystem::path &out, int workers, int draws,
               int index, const std::filesystem::path &layouts) {
    std::FILE *file = Files().open(roots, "rb");
    Files().readRootHeader(file);
    const std::uintmax_t bytes = std::filesystem::file_size(roots) - Root::headerBytes;
    assert_(bytes && bytes % Root::bytes == 0 && bytes / Root::bytes <= std::numeric_limits<int>::max(), "根文件大小无效");
    const int count = bytes / Root::bytes;
    if (!layouts.empty()) {
        assert_(index < count, "回放根序号不在文件范围内");
        DomSamples operation;
        const Root root = operation.readRoot(file, index);
        Files().close(file);
        FloatingPoint().initializeThread();
        operation.replay(root, operation.pathFor(out, index), layouts);
        return;
    }
    Files().close(file);
    std::filesystem::create_directories(out);
    const Files::Lock lock(out / "corpus.lock");
    const int enumLimit = std::max(Condition::exactBelow - 1, draws);
    const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    std::atomic<int> next(0), added(0), finished(0);
    workers = std::min(count, workers);
    std::unique_ptr<std::jthread[]> threads(new std::jthread[workers]);
    for (int worker = 0; worker < workers; ++worker)
        threads[worker] = std::jthread([&] {
            FloatingPoint().initializeThread();
            DomSamples operation;
            std::FILE *file = Files().open(roots, "rb");
            for (;;) {
                const int rootIndex = next.fetch_add(1, std::memory_order_relaxed);
                if (rootIndex >= count) break;
                try {
                    if (operation.sample(operation.pathFor(out, rootIndex), operation.readRoot(file, rootIndex), enumLimit, draws))
                        added.fetch_add(1, std::memory_order_relaxed);
                } catch (const std::exception &error) {
                    assert_(false, "采集根 " + std::to_string(rootIndex) + " 失败：" + error.what());
                }
                const int done = finished.fetch_add(1, std::memory_order_relaxed) + 1;
                if (done % 64 == 0) {
                    std::printf("roots=%d/%d\n", done, count);
                    std::fflush(stdout);
                }
            }
            Files().close(file);
        });
    for (int worker = 0; worker < workers; ++worker) threads[worker].join();
    const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    std::printf("roots=%d added=%d resumed=%d seconds=%.3f\n", count, added.load(), count - added.load(), elapsed);
}

} // 命名空间 mss::dom_sampler
