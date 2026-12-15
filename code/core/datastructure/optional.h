#pragma once

namespace mss {

// 用于 Config 的可选配置及经批准的多策略 Result。空时为 nullptr，有值时独占堆对象。
// 拷贝时深拷贝，禁止用于热路径、Pool 和 Workspace。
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

    // 直接构造空初态，返回的引用有效至下次替换、清空或销毁。
    T &emplace() {
        T *next = new T();
        delete data;
        data = next;
        return *data;
    }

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
