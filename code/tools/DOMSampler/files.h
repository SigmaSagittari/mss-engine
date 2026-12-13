#pragma once

#include "core/datastructure/bit_mask.h"
#include "core/datastructure/hash.h"

#include <cstdio>
#include <filesystem>

namespace mss::dom_sampler {

struct Root {
    static constexpr int maskBytes = 96, bytes = maskBytes + 1;
    // 根文件统一记录当前 Order 的版本和母图来源。末字节 0 表示自然母图。
    static constexpr char header[] = "DOMROOT4\0";
    static constexpr int headerBytes = sizeof(header) - 1;

    bitMask<4> mines, flags, revealed;
    unsigned char prefix;
};

struct Files {
    struct Lock {
        std::FILE *file;

        Lock(const std::filesystem::path &path);
        ~Lock();
        Lock(const Lock &) = delete;
        Lock &operator=(const Lock &) = delete;
    };

    std::FILE *open(const std::filesystem::path &path, const char *mode);
    void read(std::FILE *file, void *data, std::size_t bytes);
    void write(std::FILE *file, const void *data, std::size_t bytes);
    void readRootHeader(std::FILE *file);
    void sync(std::FILE *file);
    void close(std::FILE *file);
    void publish(const std::filesystem::path &part, const std::filesystem::path &path);
    U128 hash(const std::filesystem::path &path);
};

} // 命名空间 mss::dom_sampler
