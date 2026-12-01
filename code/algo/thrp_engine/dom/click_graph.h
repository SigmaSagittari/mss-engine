#pragma once

#include "algo/thrp_engine/thrp_type.h"
#include "core/datastructure/span.h"
#include "core/datastructure/vector_pool.h"

namespace mss::thrp_dom {

// 保存 DOM 前沿求解所用的候选双击及其覆盖关系。
struct ClickGraph {
    struct Scopes {
        vectorPool<int> values;
        vector<vectorPool<int>::vector> parts;

        // 返回当前已保存的区间数。
        int size() const { return (int)parts.size; }
        // index 是已追加的区间下标。返回借用 values 的视图，扩容或清空后失效。
        span<const int> operator[](int index) const {
            const vectorPool<int>::vector &part = parts[index];
            return {part.count ? values.data.data + part.offset : nullptr, (int)part.count};
        }
        // 清空区间和元素，保留容量。已有视图失效。
        void clear();
        // 复制一个区间。items 在本次追加期间有效，追加可使旧视图失效。
        void append(span<const int> items);
    };

    vector<int> candidates;
    Scopes graph;
    Scopes zeroScopes;
    Scopes mineScopes;
    Scopes baseScopes;

    // 返回当前图中仍需处理的基本点击单位数。
    int threeBV() const { return baseScopes.size(); }
};

} // 命名空间 mss::thrp_dom
