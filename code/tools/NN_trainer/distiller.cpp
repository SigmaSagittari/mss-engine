#include "distiller.h"

#include "core/assert.h"
#include "core/compiler.h"

#if defined(__MINGW32__) && !defined(_stdcall)
#define _stdcall __stdcall
#endif
#include <onnxruntime_cxx_api.h>

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <random>

namespace mss::nn_trainer {

struct Distiller::Workspace {
    struct Records {
        std::unique_ptr<vector<unsigned char>[]> items;
        int capacity;
        Records *nextFree;

        Records() : capacity(0), nextFree(nullptr) {}

        void reserve(int count) {
            if (count <= capacity) return;
            items.reset(new vector<unsigned char>[count]);
            capacity = count;
        }
    };

    struct Game {
        Records *samples;
        int seen;

        Game() : samples(nullptr), seen(0) {}
    };

    struct Storage {
        std::unique_ptr<Game[]> games;
        int capacity;
        vector<Records *> owned;
        Records *free;
        std::mutex mutex;

        Storage() : capacity(0), free(nullptr) {}

        ~Storage() {
            for (int i = 0; i < (int)owned.size; ++i) delete owned[i];
        }

        void reserve(int count) {
            if (count <= capacity) return;
            games.reset(new Game[count]);
            capacity = count;
        }

        Records &acquire(int count) {
            Records *slot;
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (free) {
                    slot = free;
                    free = slot->nextFree;
                } else {
                    slot = new Records;
                    owned.push_back(slot);
                }
            }
            slot->reserve(count);
            return *slot;
        }

        void release(Records &slot) {
            std::lock_guard<std::mutex> lock(mutex);
            slot.nextFree = free;
            free = &slot;
        }
    };

    Storage samples;
    struct SampleFile;
    struct Decisions;
};

struct Distiller::Workspace::SampleFile {
    std::ofstream file;
    std::mutex mutex;

    SampleFile(const std::filesystem::path &path) : file(path, std::ios::binary) {
        assert_((bool)file, "无法打开蒸馏样本文件");
    }

    void write(const Records &samples, int count) {
        std::lock_guard<std::mutex> lock(mutex);
        for (int i = 0; i < count; ++i) {
            const vector<unsigned char> &bytes = samples.items[i];
            file.write((const char *)bytes.data, bytes.size);
            assert_((bool)file, "蒸馏样本写入失败");
        }
    }

    void finish() {
        file.close();
        assert_((bool)file, "蒸馏样本文件未完整写出");
    }
};

struct Distiller::Workspace::Decisions {
    Storage &storage;
    SampleFile &output;
    const int perGame;
    const unsigned long long seed;

    Decisions(Storage &storage, SampleFile &output, int perGame, std::random_device &random)
        : storage(storage), output(output), perGame(perGame), seed((unsigned long long)random() << 32 | random()) {}

    template <typename T>
    void append(unsigned char *&out, const T &value) {
        std::memcpy(out, &value, sizeof(value));
        out += sizeof(value);
    }

    void operator()(const ParallelGameRunner::Decision &decision) {
        // Runner 保证同局回调按顺序执行，可由不同线程接力。
        Game &game = storage.games[decision.gameIndex];
        const int seen = ++game.seen;
        int slot = seen - 1;
        if (seen > perGame) {
            unsigned long long random = splitmix64(seed ^ splitmix64(decision.gameIndex) ^ seen);
            const unsigned long long limit = ~0ULL - ~0ULL % seen;
            while (random >= limit) random = splitmix64(random);
            slot = random % seen;
            if (slot >= perGame) return;
        }
        if (!game.samples) game.samples = &storage.acquire(perGame);

        static_assert(std::endian::native == std::endian::little);
        const std::uint32_t count = decision.candidates.size, chosen = decision.chosen;
        vector<unsigned char> &bytes = game.samples->items[slot];
        bytes.resize(8 + 1288 + 47 * count);
        unsigned char *out = bytes.data;
        append(out, count);
        append(out, chosen);
        const float *planes = decision.input.boardFeatures.data;
        for (int row = 0; row < 16; ++row) {
            for (int col = 0; col < 16; ++col) {
                int channel = 0;
                while (channel < 11 && planes[channel * 256 + row * 16 + col] == 0) ++channel;
                *out++ = channel | ((planes[11 * 256 + row * 16 + col] == 1) << 4)
                    | ((planes[13 * 256 + row * 16 + col] == 1) << 5) | ((planes[14 * 256 + row * 16 + col] == 1) << 6);
            }
        }
        for (int p = 12; p <= 15; p += 3)
            for (int row = 0; row < 16; ++row)
                for (int col = 0; col < 16; ++col) append(out, Ort::Float16_t(planes[p * 256 + row * 16 + col]).val);
        for (int p = 16; p < 20; ++p) append(out, Ort::Float16_t(planes[p * 256 + 0 * 16 + 0]).val);
        for (int i = 0; i < (int)count; ++i) {
            const thrp::Move &move = decision.candidates[i];
            const unsigned short cell = move.cell;
            append(out, (unsigned char)(move.kind == thrp::Move::Kind::Open ? 1 : 3));
            append(out, cell);
            append(out, move.addFlags);
            append(out, move.removeFlags);
            append(out, decision.input.moves[i].opened);
            append(out, (unsigned char)1);
            for (int j = 0; j < 9; ++j) append(out, decision.input.candidateFeatures[i][j]);
            append(out, decision.logits[i]);
        }
    }

    void operator()(const ParallelGameRunner::GameResult &result) {
        Game &game = storage.games[result.gameIndex];
        if (!game.samples) return;
        output.write(*game.samples, std::min(game.seen, perGame));
        storage.release(*game.samples);
        game.samples = nullptr;
        game.seen = 0;
    }
};

MSS_NOINLINE Distiller::Workspace &Distiller::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

void Distiller::collect(const Policy &teacher, int trainingGames, int validationGames, const std::filesystem::path &sampleDir,
                        const Config &config) {
    assert_(trainingGames > 0 && validationGames > 0 && config.samplesPerGame > 0, "蒸馏盘数与每盘样本上限须为正数");
    std::filesystem::create_directories(sampleDir);
    Workspace &workspace = getWorkspace();
    Workspace::Storage &storage = workspace.samples;
    storage.reserve(std::max(trainingGames, validationGames));
    std::random_device random;
    const auto play = [&](const char *name, int count) {
        Workspace::SampleFile output(sampleDir / name);
        Workspace::Decisions decisions(storage, output, config.samplesPerGame, random);
        ParallelGameRunner().run(teacher, ParallelGameRunner::FreshGames(count), config.runner, decisions);
        output.finish();
    };
    play("train.bin", trainingGames);
    play("validation.bin", validationGames);
}

} // 命名空间 mss::nn_trainer
