#include "core/algorithm/combination.h"

#include <bit>
#include <cmath>
#include <cstdint>
#include <mutex>

#include "core/datastructure/vector.h"

namespace mss {

struct Combination::Table {
    struct Factor {
        long double mantissa;
        long double inverse;
        std::int64_t exponent;
        std::int64_t inverseExponent;
    };

    extendableVector<Factor> factors;
    std::mutex writer;
    double high, low;
    std::int64_t exponent;

    Table() : high(0.5), low(0.0), exponent(1) {}

    // 用有符号整数承接尾数，转换为 x87 扩展格式时不依赖当前的运算精度。
    long double mantissa(double high, double low) {
        const std::int64_t top = (std::int64_t)(high * 0x1p63);
        return (long double)(top + std::llround(low * 0x1p63));
    }

    void append() {
        const double inverse = 1.0 / high;
        const double correction = (std::fma(-inverse, high, 1.0) - inverse * low) / high;
        const double sum = inverse + correction;
        int shift;
        const double invHigh = std::frexp(sum, &shift);
        const double invLow = std::ldexp(correction - (sum - inverse), -shift);
        factors.push_back({mantissa(high, low), mantissa(invHigh, invLow), exponent - 63, (std::int64_t)shift - exponent - 63});
    }
};

Combination::Table &Combination::getTable() {
    static Table table;
    return table;
}

long double Combination::choose(int n, int k) {
    const int complement = n - k;
    if (k == 0 || complement == 0) return 1.0L;
    if (k == 1 || complement == 1) return n;
    Table &table = getTable();
    if (table.factors.size() <= (std::size_t)n) extend(table, n);
    const Table::Factor &a = table.factors[n], &b = table.factors[k], &c = table.factors[complement];
    const std::int64_t shift = a.exponent + b.inverseExponent + c.inverseExponent;
    const long double product = a.mantissa * b.inverse * c.inverse;
    if (shift >= -1022 && shift <= 1023) {
        const long double value = product * std::bit_cast<double>((std::uint64_t)(shift + 1023) << 52);
        // 在阶乘舍入误差小于半个整数的范围内，恢复精确系数。
        return value < 0x1p49L ? (long double)(std::int64_t)((double)value + 0.5) : value;
    }
    return std::ldexp(product, shift > 16384 ? 16384 : (int)shift);
}

void Combination::extend(Table &table, int n) {
    const std::lock_guard<std::mutex> lock(table.writer);
    std::size_t i = table.factors.size();
    if (i > (std::size_t)n) return;
    table.factors.reserve((std::size_t)n + 1);
    if (i == 0) {
        table.append();
        ++i;
    }

    // 在写入新阶乘时保留低位误差，查询只读取已发布的尾数和指数。
    for (; i < table.factors.capacity(); ++i) {
        const double factor = (double)i;
        const double product = table.high * factor;
        const double error = std::fma(table.high, factor, -product) + table.low * factor;
        const double sum = product + error;
        int shift;
        table.high = std::frexp(sum, &shift);
        table.low = std::ldexp(error - (sum - product), -shift);
        table.exponent += shift;
        table.append();
    }
}

} // 命名空间 mss
