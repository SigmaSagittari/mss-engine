#pragma once

#include <compare>
#include <numeric>

#include "core/assert.h"

namespace mss::thrp {

// 既约的 3BV / 有效总击数。零击结算的正比值为 1/0，仅用于分布，不能作门槛。
struct Ratio {
    int numerator, denominator;

    Ratio() : numerator(0), denominator(1) {}
    Ratio(int num, int den) : numerator(num), denominator(den) {
        assert_(num >= 0 && den >= 0 && (num > 0 || den > 0), "比值须非负且分子分母不能同时为零");
        int divisor = std::gcd(num, den);
        numerator /= divisor;
        denominator /= divisor;
    }

    bool operator==(const Ratio &) const = default;
    std::strong_ordering operator<=>(const Ratio &other) const {
        return 1LL * numerator * other.denominator <=> 1LL * other.numerator * denominator;
    }
    bool reached(int threeBV, int clicks) const {
        assert_(denominator > 0 && threeBV >= 0 && clicks >= 0, "门槛须有限，3BV 和击数须非负");
        return 1LL * threeBV * denominator >= 1LL * numerator * clicks;
    }
    bool exceeded(int threeBV, int clicks) const {
        assert_(denominator > 0 && threeBV >= 0 && clicks >= 0, "门槛须有限，3BV 和击数须非负");
        return 1LL * threeBV * denominator > 1LL * numerator * clicks;
    }
};

} // 命名空间 mss::thrp
