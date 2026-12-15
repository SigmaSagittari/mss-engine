#pragma once

#include <string>

#include "core/datastructure/vector.h"

namespace mss::ui {

// 每个实例写一份文档。对象内先写 key，再写一个值。输入字符串须为 UTF-8，浮点值须有限。
struct JsonWriter {
    void object();
    void array();
    void key(const std::string &name);
    void end();
    void string(const std::string &value);
    void integer(long long value);
    void unsignedInteger(unsigned long long value);
    void number(double value);
    void boolean(bool value);
    void null();
    // 根值写完后借用，随写入器销毁失效。
    const std::string &text() const;

  private:
    std::string output;
    vector<char> stack;
    void prefix();
    void quote(const std::string &value);
    template <class T> void numeric(T value);
};

// 文档自持，根下标为 0。节点按先序存储，容器的直接子项从自身下标 + 1 开始，
// 每次跳到子项的 end，直到容器的 end。下标在重新解析或销毁后失效。
struct JsonValue {
    enum class Kind { Object, Array, String, Integer, Number, Boolean, Null };
    struct Node {
        Kind kind;
        int end;
        int name, begin, limit; // 字节池中 [name, begin) 为键，[begin, limit) 为解码字符串或标量原文。
    };

    const Node &operator[](int index) const;
    int find(int object, const std::string &name) const; // 首个同名项，缺失返回 -1。
    std::string key(int index) const;
    std::string value(int index) const;
    // 类型不符或数值超出目标范围返回 false。整数转换不经过浮点。
    bool integer(int index, long long &out) const;
    bool unsignedInteger(int index, unsigned long long &out) const;
    bool number(int index, double &out) const;

  private:
    friend bool parseJson(const std::string &text, JsonValue &out);
    vector<Node> nodes;
    std::string bytes;
    bool read(const std::string &text);
    template <class T> bool convert(int index, T &out) const;
};

// 严格解析一个 UTF-8 JSON 值，失败清空 out。
bool parseJson(const std::string &text, JsonValue &out);

} // 命名空间 mss::ui
