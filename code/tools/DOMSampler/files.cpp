#include "files.h"

#include <bit>
#include <cstring>
#include <limits>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <io.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace mss::dom_sampler {

static_assert(std::endian::native == std::endian::little && sizeof(U128) == 16);
static_assert(offsetof(Root, prefix) == Root::maskBytes && std::is_trivially_copyable_v<Root>);

Files::Lock::Lock(const std::filesystem::path &path) : file(Files().open(path, "a+b")) {
#ifdef _WIN32
    OVERLAPPED offset{};
    const HANDLE handle = (HANDLE)_get_osfhandle(_fileno(file));
    assert_(LockFileEx(handle, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &offset), "输出路径已有采样器正在写入");
#else
    assert_(flock(fileno(file), LOCK_EX | LOCK_NB) == 0, "输出路径已有采样器正在写入");
#endif
}

Files::Lock::~Lock() { Files().close(file); }

std::FILE *Files::open(const std::filesystem::path &path, const char *mode) {
#ifdef _WIN32
    wchar_t wideMode[4]{};
    for (int i = 0; mode[i]; ++i) wideMode[i] = mode[i];
    std::FILE *file = _wfopen(path.c_str(), wideMode);
#else
    std::FILE *file = std::fopen(path.c_str(), mode);
#endif
    assert_(file, "无法打开文件 " + path.string());
    return file;
}

void Files::read(std::FILE *file, void *data, std::size_t bytes) {
    assert_(!bytes || std::fread(data, 1, bytes, file) == bytes, "采样文件未完整读出");
}

void Files::write(std::FILE *file, const void *data, std::size_t bytes) {
    assert_(!bytes || std::fwrite(data, 1, bytes, file) == bytes, "采样文件未完整写出");
}

void Files::readRootHeader(std::FILE *file) {
    char magic[Root::headerBytes];
    assert_(std::fread(magic, 1, sizeof(magic), file) == sizeof(magic) &&
            std::memcmp(magic, Root::header, sizeof(magic)) == 0,
            "根文件须为自然母图 DOMROOT4。旧零前缀根可用 migrate_roots.py 转换");
}

void Files::sync(std::FILE *file) {
    assert_(std::fflush(file) == 0, "写出采样文件失败");
#ifdef _WIN32
    assert_(_commit(_fileno(file)) == 0, "同步采样文件失败");
#else
    assert_(fsync(fileno(file)) == 0, "同步采样文件失败");
#endif
}

void Files::close(std::FILE *file) { assert_(std::fclose(file) == 0, "关闭采样文件失败"); }

void Files::publish(const std::filesystem::path &part, const std::filesystem::path &path) {
#ifdef _WIN32
    assert_(MoveFileExW(part.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH), "发布采样文件失败");
#else
    std::filesystem::rename(part, path);
    const std::filesystem::path parent = path.has_parent_path() ? path.parent_path() : std::filesystem::path(".");
    const int directory = ::open(parent.c_str(), O_RDONLY | O_DIRECTORY);
    assert_(directory >= 0, "无法打开采样输出目录");
    assert_(fsync(directory) == 0, "同步采样输出目录失败");
    assert_(::close(directory) == 0, "关闭采样输出目录失败");
#endif
}

U128 Files::hash(const std::filesystem::path &path) {
    U128Hasher digest;
    unsigned char bytes[65536];
    std::FILE *file = open(path, "rb");
    for (;;) {
        const std::size_t count = std::fread(bytes, 1, sizeof(bytes), file);
        digest.mixBytes(bytes, count);
        if (count < sizeof(bytes)) break;
    }
    assert_(std::feof(file), "读取模型失败");
    close(file);
    return digest.finalize();
}

} // 命名空间 mss::dom_sampler
