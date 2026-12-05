#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <sys/locking.h>
#include <sys/stat.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

#include <zlib.h>

#include "adaptive_crn.h"
#include "game_runner.h"

namespace mss::nn_trainer {

namespace fs = std::filesystem;

inline constexpr int shardSize = 64;
static_assert(std::endian::native == std::endian::little);

inline std::string hex(unsigned long long value) {
    char text[17];
    std::snprintf(text, sizeof(text), "%016llx", value);
    return text;
}

struct FileLock {
    int fd;

    FileLock(const fs::path &path) {
#ifdef _WIN32
        fd = _wopen(path.c_str(), _O_RDWR | _O_CREAT | _O_BINARY, _S_IREAD | _S_IWRITE);
        require(fd >= 0, "无法打开采样流锁");
        if (_locking(fd, _LK_NBLCK, 1) == 0) return;
        _close(fd);
#else
        fd = open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0666);
        require(fd >= 0, "无法打开采样流锁");
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) return;
        close(fd);
#endif
        throw std::runtime_error("该种子流已有采样器运行");
    }
    FileLock(const FileLock &) = delete;
    FileLock &operator=(const FileLock &) = delete;

    ~FileLock() {
#ifdef _WIN32
        _close(fd);
#else
        close(fd);
#endif
    }
};

inline void writeDurable(const fs::path &path, const void *data, std::size_t size) {
#ifdef _WIN32
    std::FILE *raw = _wfopen(path.c_str(), L"wb");
#else
    std::FILE *raw = std::fopen(path.c_str(), "wb");
#endif
    require(raw, "无法写入分片或游标");
    std::unique_ptr<std::FILE, decltype(&std::fclose)> file(raw, std::fclose);
    require(std::fwrite(data, 1, size, raw) == size && std::fflush(raw) == 0, "写入分片或游标失败");
#ifdef _WIN32
    require(_commit(_fileno(raw)) == 0, "同步分片失败");
#else
    require(fsync(fileno(raw)) == 0, "同步分片失败");
#endif
    require(std::fclose(file.release()) == 0, "关闭分片或游标失败");
}

inline void publish(const fs::path &part, const fs::path &destination) {
    fs::rename(part, destination);
#ifndef _WIN32
    const int directory = open(destination.parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    require(directory >= 0, "无法打开分片目录进行同步");
    const int synced = fsync(directory);
    close(directory);
    require(synced == 0, "同步分片目录失败");
#endif
}

template <typename T>
void appendBytes(std::vector<unsigned char> &out, const T *data, std::size_t count) {
    if (count == 0) return;
    const unsigned char *bytes = reinterpret_cast<const unsigned char *>(data);
    out.insert(out.end(), bytes, bytes + count * sizeof(T));
}

struct Sample {
    U128 seed;
    unsigned long long gameOrdinal;
    int bv, paid;
    thrp::Move anchor;
    GameRunner::View view;
    std::vector<GameRunner::Candidate> arms;
    std::vector<unsigned char> extra;
};

inline void appendMove(std::vector<unsigned char> &bytes, const thrp::Move &move) {
    const unsigned short cell = move.cell;
    bytes.push_back((unsigned char)move.kind);
    appendBytes(bytes, &cell, 1);
    bytes.push_back(move.addFlags);
    bytes.push_back(move.removeFlags);
}

struct Cursor {
    int shards, samples;
    unsigned long long nextGame;
    int afterPaid;
    // 仅盘中提交时保存完整主轨迹。每项是实际落子，包含补旗和撤旗。
    std::vector<thrp::Move> replay;

    Cursor() : shards(0), samples(0), nextGame(0), afterPaid(-1) {}
    bool operator==(const Cursor &) const = default;

    std::string json() const {
        std::ostringstream out;
        out << '[' << shards << ',' << samples << ',' << nextGame << ',' << afterPaid;
        for (const thrp::Move &move : replay)
            out << ',' << (int)move.kind << ',' << move.cell << ',' << (int)move.addFlags << ',' << (int)move.removeFlags;
        out << ']';
        return out.str();
    }

    void parse(std::string_view data, std::string_view field) {
        const std::size_t start = data.find(field);
        const std::size_t first = data.find('[', start);
        const std::size_t last = data.find(']', first);
        require(first != data.npos && last != data.npos, "采样游标结构有误");
        std::string fields(data.substr(first + 1, last - first - 1));
        std::replace(fields.begin(), fields.end(), ',', ' ');
        std::istringstream input(fields);
        require((bool)(input >> shards >> samples >> nextGame >> afterPaid) && shards >= 0 && samples >= 0 && afterPaid >= -1,
                "采样游标字段无效");
        replay.clear();
        input >> std::ws;
        while (!input.eof()) {
            int kind, cell, add, remove;
            require(afterPaid >= 0 && (bool)(input >> kind >> cell >> add >> remove), "采样游标主轨迹截断");
            require(kind >= 1 && kind <= 3 && cell >= 0 && cell < cells && add >= 0 && add <= 255 &&
                    remove >= 0 && remove <= 255 && !(add & remove) && (kind == 3 || !(add | remove)),
                    "采样游标的招法无效");
            replay.push_back({(thrp::Move::Kind)kind, cell, (unsigned char)add, (unsigned char)remove});
            input >> std::ws;
        }
        require(afterPaid < 0 || !replay.empty(), "盘中游标缺少主轨迹");
    }
};

struct Shards {
    const fs::path directory, cursorPath;
    const std::string identity;
    const unsigned int budget;
    FileLock lock;
    Cursor saved, current;
    std::vector<unsigned char> payload;
    int buffered;

    Shards(const fs::path &out, unsigned long long seedOffset, const std::string &signature, int rollouts)
        : directory(openStream(out, seedOffset)), cursorPath(directory / "cursor.json"), identity(signature), budget(rollouts),
          lock(directory / ".collector.lock"), payload(sizeof(unsigned int)), buffered(0) {
        int count = 0;
        for (const fs::directory_entry &entry : fs::directory_iterator(directory)) {
            if (entry.path().extension() == ".bin" && entry.path().filename().string().starts_with("shard-")) ++count;
        }
        for (int i = 0; i < count; ++i) require(fs::is_regular_file(path(i)), "分片编号不连续");
        if (fs::exists(cursorPath)) {
            std::ifstream file(cursorPath);
            const std::string data{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
            require(data.find("\"signature\":\"" + identity + '"') != data.npos, "续跑签名与当前采样配置、模型或策略不符");
            saved.parse(data, "\"published\"");
            if (data.find("\"pending\"") != data.npos) {
                Cursor pending;
                pending.parse(data, "\"pending\"");
                if (pending.shards == count) saved = pending;
                require(saved.shards == count, "游标与分片数量不一致");
                save(saved);
            }
            require(saved.shards == count, "游标与分片数量不一致");
        } else {
            require(count == 0, "有分片的种子流缺少游标");
            save(saved);
        }
        current = saved;
        fs::remove(partPath(count));
        fs::remove(directory / "cursor.json.part");
    }

    bool append(const Sample &sample, const WorldPool::Result &worlds, const AdaptiveCrn::Result &result,
                bool last, const std::vector<thrp::Move> &replay) {
        const std::vector<GameRunner::Candidate> &arms = sample.arms;
        require(arms.size() <= 65535, "分片招法数超出 16 位范围");
        const unsigned long long game[]{sample.seed.lo, sample.seed.hi, sample.gameOrdinal};
        const unsigned short shape[]{(unsigned short)sample.paid, (unsigned short)sample.bv};
        const unsigned short count = arms.size();
        appendBytes(payload, game, 3);
        appendBytes(payload, shape, 2);
        appendMove(payload, sample.anchor);
        appendBytes(payload, &count, 1);
        appendBytes(payload, sample.view.data(), sample.view.size());
        for (const GameRunner::Candidate &arm : arms) {
            appendMove(payload, arm.move);
            payload.push_back(arm.reveal);
            payload.push_back(arm.alive);
        }

        const unsigned int maps = result.maps();
        require(maps > 0 && maps <= worlds.worlds.size && (unsigned int)result.calls <= budget, "分片的采样计数无效");
        payload.push_back(worlds.enumerated);
        const unsigned int counts[]{budget, maps, (unsigned int)result.calls};
        appendBytes(payload, counts, 3);
        for (unsigned int i = 0; i < maps; ++i) payload.push_back(worlds.worlds[i].bv);
        int index = 0;
        for (const GameRunner::Candidate &candidate : arms) {
            const AdaptiveCrn::Arm *arm = candidate.alive ? &result.arms[index++] : nullptr;
            const unsigned int tally[]{arm ? (unsigned int)arm->wins : 0, arm ? (unsigned int)arm->losses : 0};
            const double mean = arm ? arm->mean() : std::numeric_limits<double>::quiet_NaN();
            appendBytes(payload, tally, 2);
            appendBytes(payload, &mean, 1);
            if (arm && arm->records.count) appendBytes(payload, result.records.data.data + arm->records.offset, arm->records.count);
        }
        require(index == (int)result.arms.size, "分片候选招法与采样记录不同步");
        require(sample.extra.size() <= std::numeric_limits<unsigned int>::max(), "策略扩展块太大");
        const unsigned int extra = sample.extra.size();
        appendBytes(payload, &extra, 1);
        appendBytes(payload, sample.extra.data(), extra);

        ++current.samples;
        current.nextGame = sample.gameOrdinal + last;
        current.afterPaid = last ? -1 : sample.paid;
        if (last) current.replay.clear();
        else current.replay = replay;
        if (++buffered < shardSize) return false;
        flush();
        return true;
    }

    void flush() {
        if (!buffered) {
            if (current != saved) {
                save(current);
                saved = current;
            }
            return;
        }
        const unsigned int count = buffered;
        std::memcpy(payload.data(), &count, sizeof(count));
        require(payload.size() <= std::numeric_limits<unsigned int>::max(), "二进制分片过大");
        const unsigned int length = payload.size();
        const unsigned int crc = crc32(0, payload.data(), length);
        constexpr int header = 16;
        uLongf packedSize = compressBound(length);
        std::vector<unsigned char> packed(header + packedSize);
        std::memcpy(packed.data(), "THRPNN1", 8);
        std::memcpy(packed.data() + 8, &length, sizeof(length));
        std::memcpy(packed.data() + 12, &crc, sizeof(crc));
        require(compress2(packed.data() + header, &packedSize, payload.data(), length, Z_DEFAULT_COMPRESSION) == Z_OK,
                "分片压缩失败");
        const int index = saved.shards;
        const fs::path part = partPath(index);
        writeDurable(part, packed.data(), header + packedSize);
        ++current.shards;
        save(saved, &current);
        publish(part, path(index));
        save(current);
        saved = current;
        payload.resize(sizeof(count));
        buffered = 0;
    }

  private:
    fs::path openStream(const fs::path &out, unsigned long long seedOffset) {
        fs::path path = fs::absolute(out / ("stream-" + hex(seedOffset)));
        fs::create_directories(path);
        return path;
    }

    fs::path path(int index) const {
        char name[32];
        std::snprintf(name, sizeof(name), "shard-%06d.bin", index);
        return directory / name;
    }

    fs::path partPath(int index) const { return fs::path(path(index)).concat(".part"); }

    void save(const Cursor &published, const Cursor *pending = nullptr) const {
        std::string json = "{\"signature\":\"" + identity + "\",\"published\":" + published.json();
        if (pending) json += ",\"pending\":" + pending->json();
        json += "}\n";
        const fs::path part = directory / "cursor.json.part";
        writeDurable(part, json.data(), json.size());
        publish(part, cursorPath);
    }
};

// 离线逐片解压并校验。续跑只检查文件名和游标，历史分片无需解压。
struct ShardReader {
    struct Summary {
        int shards, samples;
        unsigned long long calls, extraBytes;

        Summary() : shards(0), samples(0), calls(0), extraBytes(0) {}
    };

    Summary verify(const fs::path &path) {
        Summary summary;
        const auto discard = [](span<const unsigned char>) {};
        if (fs::is_regular_file(path)) read(path, summary, discard);
        else {
            for (const fs::directory_entry &entry : fs::recursive_directory_iterator(path)) {
                const fs::path &file = entry.path();
                if (file.extension() == ".bin" && file.filename().string().starts_with("shard-")) read(file, summary, discard);
            }
        }
        require(summary.shards > 0, "没有可校验的分片");
        return summary;
    }

    // 接收逐样本的原始字节。视图只在回调返回前有效。
    template <typename Callback>
    void read(const fs::path &file, Summary &summary, const Callback &sample) {
        std::ifstream input(file, std::ios::binary);
        require(input.is_open(), "无法读取采样分片");
        const std::vector<unsigned char> packed{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
        require(packed.size() >= 16 && packed.size() <= std::numeric_limits<unsigned int>::max(), "分片头截断或过大");
        Reader header{packed, 0};
        const span<const unsigned char> magic = header.take(8);
        const bool unified = std::memcmp(magic.data, "THRPNN1", 8) == 0;
        const bool single = std::memcmp(magic.data, "THRPV2D", 8) == 0;
        const bool legacyC = std::memcmp(magic.data, "THRPV2C", 8) == 0;
        require(unified || single || legacyC || std::memcmp(magic.data, "THRPV2B", 8) == 0, "未知分片格式");
        const unsigned int length = header.number<unsigned int>();
        const unsigned int crc = header.number<unsigned int>();
        const unsigned int legacyWorlds = legacyC ? header.number<unsigned int>() : 256;
        require(length >= sizeof(unsigned int) && length <= std::numeric_limits<int>::max() && legacyWorlds,
                "分片存档长度无效");
        std::vector<unsigned char> raw(length);
        uLongf expanded = length;
        uLong remaining = packed.size() - header.at;
        const uLong compressed = remaining;
        require(uncompress2(raw.data(), &expanded, packed.data() + header.at, &remaining) == Z_OK &&
                expanded == length && remaining == compressed && crc32(0, raw.data(), length) == crc, "分片压缩数据或 CRC32 无效");
        Reader row{raw, 0};
        const unsigned int count = row.number<unsigned int>();
        require(count > 0 && count <= shardSize, "分片样本数无效");
        for (unsigned int i = 0; i < count; ++i) {
            const int begin = row.at;
            row.take(24);
            row.take(4);
            if (unified) row.move();
            else row.take(2);
            const int arms = row.number<unsigned short>();
            require(arms > 0, "分片无候选");
            std::vector<unsigned char> alive;
            alive.reserve(arms);
            if (unified) {
                for (unsigned char value : row.take(cells)) require(value <= 14, "分片盘面编码无效");
                for (int j = 0; j < arms; ++j) {
                    row.move();
                    row.take(1);
                    alive.push_back(row.number<unsigned char>());
                }
            } else {
                const int chosen = single ? 0 : row.number<unsigned short>();
                const int tail = single ? 0 : row.number<unsigned short>();
                row.take(24 * cells * sizeof(float));
                row.take(4 * arms);
                for (unsigned char value : row.take(arms)) alive.push_back(value);
                row.take(14 * arms * sizeof(float));
                if (!single) {
                    row.take(2ULL * (chosen + tail) + 2ULL * legacyWorlds + 2ULL * legacyWorlds * chosen);
                    sample(span<const unsigned char>{raw.data() + begin, row.at - begin});
                    continue;
                }
            }
            for (unsigned char value : alive) require(value <= 1, "分片存活标志无效");
            checkCrn(row, alive, summary);
            if (unified) {
                const unsigned int extra = row.number<unsigned int>();
                row.take(extra);
                summary.extraBytes += extra;
            }
            sample(span<const unsigned char>{raw.data() + begin, row.at - begin});
        }
        require(row.at == (int)raw.size(), "分片多出未解析字节");
        ++summary.shards;
        summary.samples += count;
    }

  private:
    struct Reader {
        const std::vector<unsigned char> &bytes;
        int at;

        span<const unsigned char> take(unsigned long long count) {
            require(count <= bytes.size() - at, "分片记录截断");
            const unsigned char *start = bytes.data() + at;
            at += (int)count;
            return {start, (int)count};
        }

        template <typename T> T number() {
            T value;
            std::memcpy(&value, take(sizeof(T)).data, sizeof(T));
            return value;
        }

        void move() {
            const unsigned char kind = number<unsigned char>();
            const unsigned short cell = number<unsigned short>();
            const unsigned char add = number<unsigned char>(), remove = number<unsigned char>();
            require(kind >= 1 && kind <= 3 && cell < cells && !(add & remove) && (kind == 3 || !(add | remove)),
                    "分片动作编码无效");
        }
    };

    void checkCrn(Reader &row, const std::vector<unsigned char> &alive, Summary &summary) {
        const unsigned char enumerated = row.number<unsigned char>();
        const unsigned int budget = row.number<unsigned int>(), maps = row.number<unsigned int>(), calls = row.number<unsigned int>();
        require(enumerated <= 1 && maps > 0 && maps <= calls && calls <= budget, "分片 CRN 计数无效");
        const span<const unsigned char> worldBv = row.take(maps);
        for (unsigned char bv : worldBv) require(bv > 0 && bv <= 216, "分片雷图 3BV 无效");
        unsigned long long total = 0;
        unsigned int longest = 0;
        for (unsigned char live : alive) {
            const unsigned int wins = row.number<unsigned int>(), losses = row.number<unsigned int>();
            const double mean = row.number<double>();
            const unsigned long long used = (unsigned long long)wins + losses;
            require(used <= maps && (!used || live) && (used ? std::isfinite(mean) && mean >= 0 : std::isnan(mean)),
                    "分片招法的记录计数或均分无效");
            unsigned int won = 0, world = 0;
            for (unsigned char outcome : row.take(used)) {
                require(outcome == 255 || outcome <= worldBv[world], "分片结果码与 3BV 不相容");
                ++world;
                won += outcome != 0;
            }
            require(won == wins, "分片胜负计数与结果码不符");
            total += used;
            longest = std::max(longest, (unsigned int)used);
        }
        require(total == calls && longest == maps, "分片 CRN 前缀计数不符");
        summary.calls += calls;
    }
};

} // 命名空间 mss::nn_trainer

