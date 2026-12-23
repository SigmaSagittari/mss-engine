#include "condition.h"

#include "tools/NN_trainer/parallel_game_runner.h"
#include "game/game.h"

#include <algorithm>
#include <cstring>
#include <random>

namespace mss::dom_sampler {

struct RootDecisions {
    struct GameRoot {
        Root root;
        U128 source;
        int eligible;

        GameRoot() : root{}, source{}, eligible(0) {}
    };

    // Runner 在同一局内按顺序回调；不同局只访问各自的记录。
    static constexpr int batchSize = 128;
    GameRoot games[batchSize];

    void operator()(const nn_trainer::ParallelGameRunner::Decision &decision) {
        Workspace &workspace = getWorkspace();
        probability::ObservedBoard::Result &board = workspace.observed;
        Position::Pool &positions = workspace.positions;
        Random &random = workspace.random;
        using Cell = probability::ObservedBoard::CellState;
        bitMask<4> revealed, flags;
        board.cells.fill(Cell::Hidden);
        for (int cell = 0; cell < 256; ++cell) {
            if (decision.input.boardFeatures[10 * 256 + cell]) flags.set(cell);
            for (int digit = 0; digit <= 8; ++digit) {
                if (!decision.input.boardFeatures[digit * 256 + cell]) continue;
                revealed.set(cell);
                board.cells[0][cell] = (Cell)digit;
                break;
            }
        }
        positions.clear();
        Position solver;
        Position::State position = solver.analyze(board, positions, {{probability::ShapeSolver::Config::Order::Auto}});
        if (solver.countWays(position, positions) < Condition::exactBelow) return;
        GameRoot &game = games[decision.gameIndex];
        if (uniform(random, ++game.eligible)) return;
        game.root.revealed = revealed;
        game.root.flags = flags;
    }

    void operator()(const nn_trainer::ParallelGameRunner::GameResult &result) {
        GameRoot &game = games[result.gameIndex];
        if (!game.eligible) return;
        Workspace &workspace = getWorkspace();
        Grid<char> &layout = workspace.layout;
        layout.fill(0);
        Random field(result.gameSeed.lo, result.gameSeed.hi);
        Minefield().generate(layout, 40, field);
        Root &root = game.root;
        for (int cell = 0; cell < 256; ++cell) if (layout[0][cell]) root.mines.set(cell);

        Condition condition;
        Position solver;
        Position::Pool &positions = workspace.positions;
        positions.clear();
        probability::ObservedBoard::Result &board = workspace.observed;
        Random &random = workspace.random;
        condition.observe(root, board);
        Position::State position = solver.analyze(board, positions, {{probability::ShapeSolver::Config::Order::Auto}});
        Order order;
        condition.order(position, positions, order);
        using Cell = probability::ObservedBoard::CellState;
        vector<probability::ObservedBoard::Delta::Change> &changes = workspace.changes;
        int upper = order.count;
        // 相容图数随 k 单调不增。一次不合法就淘汰该长度和更长的前缀，剩余合法长度仍等概率。
        do {
            root.prefix = uniform(random, upper + 1);
            if (!root.prefix) break;
            changes.resize(root.prefix);
            for (int i = 0; i < root.prefix; ++i) {
                const int cell = order.cells[i];
                changes[i] = {cell, Cell::Hidden, condition.assignment(root, cell)};
            }
            if (solver.countWays(position, changes, positions) >= Condition::exactBelow) break;
            upper = root.prefix - 1;
        } while (true);
        game.source = result.gameSeed;
    }

private:
    struct Workspace {
        std::random_device seed;
        Random random;
        Grid<char> layout;
        probability::ObservedBoard::Result observed;
        Position::Pool positions;
        vector<probability::ObservedBoard::Delta::Change> changes;

        Workspace() : random((unsigned long long)seed() << 32 | seed(), (unsigned long long)seed() << 32 | seed()),
                      layout(16, 16, 0), observed(16, 16, 40) {}
    };

    MSS_NOINLINE Workspace &getWorkspace() {
        static thread_local Workspace workspace;
        return workspace;
    }

    int uniform(Random &random, int size) {
        const unsigned long long limit = ~0ULL - ~0ULL % size;
        unsigned long long draw;
        do draw = random.next(); while (draw >= limit);
        return draw % size;
    }
};

void sampleRoots(const std::filesystem::path &model, const std::filesystem::path &out, int target, int workers,
                 const nn_trainer::InferReservoir::Config &inference) {
    using namespace nn_trainer;
    struct SourceHeader { char magic[8]; U128 model; };

    if (out.has_parent_path()) std::filesystem::create_directories(out.parent_path());
    const std::filesystem::path sources = out.string() + ".games";
    const Files::Lock lock(out.string() + ".lock");
    Files files;
    const SourceHeader header{{'D','O','M','G','A','M','E','2'}, files.hash(model)};
    // 源 ID 先同步，随后发布等量的根。中断后按根文件的完整记录数截去多出的 ID。
    std::FILE *roots = files.open(out, "a+b");
    const std::uintmax_t size = std::filesystem::file_size(out);
    if (!size) {
        files.write(roots, Root::header, Root::headerBytes);
        files.sync(roots);
    } else {
        std::rewind(roots);
        files.readRootHeader(roots);
    }
    files.close(roots);
    const std::uintmax_t bytes = size ? size - Root::headerBytes : 0;
    std::FILE *ids = files.open(sources, "a+b");
    if (!std::filesystem::file_size(sources)) {
        assert_(!bytes, "已有根缺少对应的源对局 ID");
        files.write(ids, &header, sizeof(header));
        files.sync(ids);
    } else {
        SourceHeader stored{};
        std::rewind(ids);
        files.read(ids, &stored, sizeof(stored));
        assert_(std::memcmp(stored.magic, header.magic, sizeof(header.magic)) == 0 &&
                stored.model == header.model, "续跑需要相同模型和新格式的源对局文件");
    }
    files.close(ids);
    const std::uintmax_t count = bytes / Root::bytes;
    const std::uintmax_t idsSize = sizeof(header) + count * sizeof(U128);
    assert_(std::filesystem::file_size(sources) >= idsSize, "根与源对局 ID 未对齐");
    if (bytes % Root::bytes) std::filesystem::resize_file(out, Root::headerBytes + count * Root::bytes);
    if (std::filesystem::file_size(sources) != idsSize) std::filesystem::resize_file(sources, idsSize);
    std::printf("resume roots=%llu/%d\n", (unsigned long long)count, target);
    if (count >= (unsigned long long)target) return;

    roots = files.open(out, "ab");
    ids = files.open(sources, "ab");
    const Policy policy = SingleNet(model);
    const ParallelGameRunner::Config config(inference, workers);
    int completed = count;
    while (completed < target) {
        const int games = std::min(RootDecisions::batchSize, target - completed);
        RootDecisions decision;
        ParallelGameRunner().run(policy, ParallelGameRunner::FreshGames(games, true), config, decision);
        for (int i = 0; i < games; ++i) {
            const RootDecisions::GameRoot &game = decision.games[i];
            if (game.eligible) files.write(ids, &game.source, sizeof(U128));
        }
        files.sync(ids);
        for (int i = 0; i < games; ++i) {
            const RootDecisions::GameRoot &game = decision.games[i];
            if (!game.eligible) continue;
            files.write(roots, &game.root, Root::bytes);
            ++completed;
        }
        files.sync(roots);
        std::printf("roots=%d/%d\n", completed, target);
        std::fflush(stdout);
    }
    files.close(roots);
    files.close(ids);
}

} // 命名空间 mss::dom_sampler
