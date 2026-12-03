#pragma once

namespace mss {

// 仅允许在 Config 中使用的可选值包装：空时为 nullptr，有值时独占一份堆上对象。
// 拷贝时深拷贝，不用于热路径或业务结果对象。
template <typename T> struct optional {
    T *data;

    optional() : data(nullptr) {}
    optional(const T &value) : data(new T(value)) {}
    optional(const optional &other) : data(other.data ? new T(*other.data) : nullptr) {}

    optional &operator=(const optional &other) {
        if (this == &other) return *this;
        T *copy = other.data ? new T(*other.data) : nullptr;
        delete data;
        data = copy;
        return *this;
    }

    optional &operator=(const T &value) {
        T *copy = new T(value);
        delete data;
        data = copy;
        return *this;
    }

    ~optional() { delete data; }

    void clear() {
        delete data;
        data = nullptr;
    }

    bool hasValue() const { return data != nullptr; }
    T &operator*() { return *data; }
    const T &operator*() const { return *data; }
    T *operator->() { return data; }
    const T *operator->() const { return data; }
};

} // 命名空间 mss
