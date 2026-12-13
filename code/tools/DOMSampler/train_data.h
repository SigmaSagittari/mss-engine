#pragma once

#include "files.h"

#include <functional>

namespace mss::dom_sampler {

// 只按原顺序读取现有标签并复原雷位，返回分片中的采样模式。
int replayTrainingRoot(const Root &root, const std::filesystem::path &source,
                       const std::function<void(const bitMask<4> &, int dom, int bv, unsigned int draw)> &visit);

void writeTrainCache(const std::filesystem::path &roots, const std::filesystem::path &corpus,
                     const std::filesystem::path &out, int workers, int index);
void writeTrainReference(const std::filesystem::path &roots, const std::filesystem::path &corpus,
                         const std::filesystem::path &out, int index);
void serveGenerationTest();

} // 命名空间 mss::dom_sampler

