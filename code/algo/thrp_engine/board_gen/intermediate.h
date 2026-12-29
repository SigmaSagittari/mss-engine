#pragma once

#include "algo/thrp_engine/base/ratio.h"
#include "core/datastructure/vector.h"

namespace mss::thrp {

// 中级空盘筛选。近似步骤只淘汰候选，直接通过必须有预算内的解法。
struct Intermediate {
    struct Board {
        // 危险：批量发盘不预清零。按行优先从低位起排，调用方写满 mines，screen 写满其余两组。
        unsigned long long mines[4], zeros[4], isolated[4];
        int threeBV; // 通过或待复核时有效。
        // 危险：省去逐盘填表。仅 Verify 返回前写入零格所属区域的最小格号，其他位置不可读。
        unsigned char zeroId[256];
    };

    enum class Verdict { Reject, Accept, Verify };

    // 16×16、40 雷，有限门槛至少 160%。通过或待复核时，budget 是实际门槛允许的总击数。
    Verdict screen(Board &board, Ratio target, int &budget);
    // 筛选后取最大零区的行优先格号，大小相同时取最小格号所在区。
    void opening(const Board &board, vector<int> &out);

  private:
    struct Workspace;
};

} // 命名空间 mss::thrp
