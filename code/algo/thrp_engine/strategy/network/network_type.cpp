#include "algo/thrp_engine/strategy/network/network_type.h"

#include <bit>
#include <cmath>
#include <cstring>

#include "core/assert.h"

namespace mss::thrp {

NetworkType::Model::Model() : data{} {}

// MSSNN03 只有中级条件模型。未加载时按会话接口约定返回空规格。
bool NetworkType::Model::conditional() const { return hasWeights(); }
int NetworkType::Model::rows() const { return hasWeights() ? 16 : 0; }
int NetworkType::Model::cols() const { return hasWeights() ? 16 : 0; }

bool NetworkType::Model::loadBundle(span<const unsigned char> bytes) {
    // 小端版本 03 的头部记录规格、标志、两段长度、校准点数和效率偏置。
    // 为了减小网页下载体积，大量网络权重用 FP16 保存，加载时转回 float。两张小校准表直接存 FP32。
    if (bytes.size < 36 || std::memcmp(bytes.data, "MSSNN03", 8)) return false;
    auto word = [&](int offset) {
        const unsigned char *p = bytes.data + offset;
        return (unsigned)p[0] | (unsigned)p[1] << 8 | (unsigned)p[2] << 16 | (unsigned)p[3] << 24;
    };
    const unsigned w = word(8), blocks = word(12), flags = word(16), knots = word(28);
    if (!((w == 96 && blocks == 4) || (w == 64 && blocks == 2)) || (flags != 1 && flags != 2) || knots < 2 || knots > 65535) return false;
    // 输入卷积、前后两组残差块、上下文、两个动作头及三组条件参数。
    const int policy = 181*w + 4*blocks*(9*w + 1)*w + (2*w + 1)*w + (10*w + 17)*w + 2 + 18*w;
    const int helper = 49602;
    const int tableSize = 2*((int)knots + 17), start = 36 + 4*tableSize;
    const int count = policy + helper;
    if (word(20) != (unsigned)policy || word(24) != helper || bytes.size != start + 2*count) return false;
    const float boost = std::bit_cast<float>(word(32));
    if (!std::isfinite(boost) || boost < 0 || boost > 1) return false;
    auto entry = [&](int i) { return std::bit_cast<float>(word(36 + 4*i)); };
    for (int i = 0; i < tableSize; i += 2) {
        const float x = entry(i), y = entry(i + 1);
        if (!std::isfinite(x) || !std::isfinite(y) || x <= 0 || y <= 0 ||
            (i && i != 2*(int)knots && x <= entry(i - 2))) return false;
    }
    if (entry(0) != 0.15f || entry(2*(int)knots - 2) != 1.20f) return false;
    for (int i = start + 1; i < bytes.size; i += 2)
        if ((bytes[i] & 0x7c) == 0x7c) return false;

    data.width = w;
    data.blocks = blocks;
    data.policySize = policy;
    data.knots = knots;
    data.expSlope = flags == 2;
    data.boost = boost;
    data.tables.resize(tableSize);
    for (int i = 0; i < tableSize; ++i) data.tables[i] = entry(i);
    data.weights.resize(count);
    for (int i = 0; i < count; ++i) {
        const unsigned char *p = bytes.data + start + 2*i;
        const unsigned h = p[0] | p[1] << 8, mag = h & 0x7fff;
        // 非规格化数是 2^-24 的整数倍，规格化数直接调整指数偏置。
        const float v = mag < 1024 ? mag * 0x1p-24f : std::bit_cast<float>((mag << 13) + (112u << 23));
        data.weights[i] = h & 0x8000 ? -v : v;
    }
    return true;
}

float NetworkType::Model::Weights::scoreScale(float lambda) const {
    assert_(lambda >= 0.15f && lambda <= 1.20f, "斜率未落在模型校准范围内");
    int hi = 2;
    while (hi + 2 < 2*knots && lambda > tables[hi]) hi += 2;
    const float t = (lambda - tables[hi - 2]) / (tables[hi] - tables[hi - 2]);
    return tables[hi - 1] + t * (tables[hi + 1] - tables[hi - 1]);
}

} // 命名空间 mss::thrp
