#include "ui/internal/json.h"

#include <charconv>
#include <cmath>
#include <limits>

#include "core/assert.h"

namespace mss::ui {

struct JsonText {
    bool valid(const std::string &text) {
        for (std::string::size_type i = 0; i < text.size();) {
            const unsigned char c = text[i++];
            if (c < 128) continue;
            if (c < 0xc2 || c > 0xf4) return false;
            const int count = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
            if (text.size() - i < (unsigned)count) return false;
            const unsigned char next = text[i];
            if ((c == 0xe0 && next < 0xa0) || (c == 0xed && next >= 0xa0) ||
                (c == 0xf0 && next < 0x90) || (c == 0xf4 && next >= 0x90)) return false;
            for (int j = 0; j < count; ++j)
                if ((text[i++] & 0xc0) != 0x80) return false;
        }
        return true;
    }

    void append(std::string &out, int code) {
        if (code < 128) out += (char)code;
        else {
            if (code < 2048) out += (char)(0xc0 | (code >> 6));
            else {
                if (code < 65536) out += (char)(0xe0 | (code >> 12));
                else {
                    out += (char)(0xf0 | (code >> 18));
                    out += (char)(0x80 | ((code >> 12) & 63));
                }
                out += (char)(0x80 | ((code >> 6) & 63));
            }
            out += (char)(0x80 | (code & 63));
        }
    }
};

void JsonWriter::prefix() {
    if (!stack.size) {
        assert_(output.empty(), "根值已写入");
        return;
    }
    char &state = stack[stack.size - 1];
    assert_(state != '{', "对象缺少键");
    if (state == ':') state = '{';
    else if (output.back() != '[') output += ',';
}

void JsonWriter::object() {
    prefix();
    output += '{';
    stack.push_back('{');
}

void JsonWriter::array() {
    prefix();
    output += '[';
    stack.push_back('[');
}

void JsonWriter::end() {
    assert_(stack.size && stack[stack.size - 1] != ':', "容器未开始或键缺少值");
    output += stack[--stack.size] == '{' ? '}' : ']';
}

void JsonWriter::quote(const std::string &value) {
    assert_(JsonText().valid(value), "字符串须为有效 UTF-8");
    output += '"';
    for (unsigned char c : value) {
        if (c == '"' || c == '\\') output += '\\';
        if (c < 32) {
            const char *hex = "0123456789abcdef";
            output += "\\u00";
            output += hex[c >> 4];
            output += hex[c & 15];
        } else output += (char)c;
    }
    output += '"';
}

void JsonWriter::key(const std::string &name) {
    assert_(stack.size && stack[stack.size - 1] == '{', "键必须写在对象中");
    if (output.back() != '{') output += ',';
    quote(name);
    output += ':';
    stack[stack.size - 1] = ':';
}

void JsonWriter::string(const std::string &value) {
    prefix();
    quote(value);
}

template <class T>
void JsonWriter::numeric(T value) {
    prefix();
    // 危险：仅追加 to_chars 实际写入的十进制字符，长度覆盖双精度最短表示和 64 位整数。
    char digits[32];
    const auto [end, error] = std::to_chars(digits, digits + sizeof(digits), value);
    assert_(error == std::errc(), "数值转换失败");
    output.append(digits, end);
}

void JsonWriter::integer(long long value) { numeric(value); }
void JsonWriter::unsignedInteger(unsigned long long value) { numeric(value); }

void JsonWriter::number(double value) {
    assert_(std::isfinite(value), "JSON 浮点数须有限");
    numeric(value);
}

void JsonWriter::boolean(bool value) {
    prefix();
    output += value ? "true" : "false";
}

void JsonWriter::null() {
    prefix();
    output += "null";
}

const std::string &JsonWriter::text() const {
    assert_(!stack.size && !output.empty(), "JSON 尚未写完");
    return output;
}

const JsonValue::Node &JsonValue::operator[](int index) const { return nodes[index]; }

int JsonValue::find(int object, const std::string &name) const {
    for (int i = object + 1; i < nodes[object].end; i = nodes[i].end)
        if (!bytes.compare(nodes[i].name, nodes[i].begin - nodes[i].name, name)) return i;
    return -1;
}

std::string JsonValue::key(int index) const {
    const Node &node = nodes[index];
    return bytes.substr(node.name, node.begin - node.name);
}

std::string JsonValue::value(int index) const {
    const Node &node = nodes[index];
    return bytes.substr(node.begin, node.limit - node.begin);
}

template <class T>
bool JsonValue::convert(int index, T &out) const {
    const Node &node = nodes[index];
    const char *end = bytes.data() + node.limit;
    const auto [next, error] = std::from_chars(bytes.data() + node.begin, end, out);
    return error == std::errc() && next == end;
}

bool JsonValue::integer(int index, long long &out) const {
    return nodes[index].kind == Kind::Integer && convert(index, out);
}

bool JsonValue::unsignedInteger(int index, unsigned long long &out) const {
    return nodes[index].kind == Kind::Integer && convert(index, out);
}

bool JsonValue::number(int index, double &out) const {
    return (nodes[index].kind == Kind::Number || nodes[index].kind == Kind::Integer) && convert(index, out);
}

bool JsonValue::read(const std::string &text) {
    if (text.size() >= (std::numeric_limits<int>::max)() || !JsonText().valid(text)) return false;
    const int length = (int)text.size();
    int pos = 0;
    auto skip = [&]() {
        while (pos < length && (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\n' || text[pos] == '\r')) ++pos;
    };
    auto take = [&](char c) {
        if (text[pos] != c) return false;
        ++pos;
        return true;
    };
    auto hex = [&]() {
        if (length - pos < 4) return -1;
        int code = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = text[pos++];
            if (c >= '0' && c <= '9') code = code * 16 + c - '0';
            else if (c >= 'a' && c <= 'f') code = code * 16 + c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') code = code * 16 + c - 'A' + 10;
            else return -1;
        }
        return code;
    };
    auto string = [&]() {
        if (!take('"')) return false;
        while (pos < length) {
            const char c = text[pos++];
            if (c == '"') return true;
            if ((unsigned char)c < 32) return false;
            if (c != '\\') {
                bytes += c;
                continue;
            }
            if (pos == length) return false;
            const char escaped = text[pos++];
            if (escaped == '"' || escaped == '\\' || escaped == '/') bytes += escaped;
            else if (escaped == 'b') bytes += '\b';
            else if (escaped == 'f') bytes += '\f';
            else if (escaped == 'n') bytes += '\n';
            else if (escaped == 'r') bytes += '\r';
            else if (escaped == 't') bytes += '\t';
            else if (escaped == 'u') {
                int code = hex();
                if (code < 0 || (code >= 0xdc00 && code <= 0xdfff)) return false;
                if (code >= 0xd800 && code <= 0xdbff) {
                    if (!take('\\') || !take('u')) return false;
                    const int low = hex();
                    if (low < 0xdc00 || low > 0xdfff) return false;
                    code = 0x10000 + (code - 0xd800) * 1024 + low - 0xdc00;
                }
                JsonText().append(bytes, code);
            } else return false;
        }
        return false;
    };
    auto digits = [&]() {
        const int start = pos;
        while (text[pos] >= '0' && text[pos] <= '9') ++pos;
        return pos != start;
    };
    // 未闭合容器的 end 暂存父下标，闭合时填入子树终点。嵌套深度不消耗调用栈。
    int parent = -1;
    skip();
    for (;;) {
        const int name = (int)bytes.size();
        if (parent >= 0 && nodes[parent].kind == Kind::Object) {
            if (!string()) return false;
            skip();
            if (!take(':')) return false;
            skip();
        }
        const int begin = (int)bytes.size(), index = (int)nodes.size;
        if (text[pos] == '{' || text[pos] == '[') {
            const bool object = text[pos++] == '{';
            nodes.push_back({object ? Kind::Object : Kind::Array, parent, name, begin, begin});
            skip();
            if (!take(object ? '}' : ']')) {
                parent = index;
                continue;
            }
            nodes[index].end = index + 1;
        } else {
            Kind kind = Kind::String;
            if (text[pos] == '"') {
                if (!string()) return false;
            } else {
                const int start = pos;
                if (!text.compare(pos, 4, "null")) {
                    kind = Kind::Null;
                    pos += 4;
                } else if (!text.compare(pos, 4, "true")) {
                    kind = Kind::Boolean;
                    pos += 4;
                } else if (!text.compare(pos, 5, "false")) {
                    kind = Kind::Boolean;
                    pos += 5;
                } else {
                    kind = Kind::Integer;
                    take('-');
                    if (!take('0') && !digits()) return false;
                    if (take('.')) {
                        if (!digits()) return false;
                        kind = Kind::Number;
                    }
                    if (take('e') || take('E')) {
                        if (!take('+')) take('-');
                        if (!digits()) return false;
                        kind = Kind::Number;
                    }
                }
                bytes.append(text, start, pos - start);
            }
            nodes.push_back({kind, index + 1, name, begin, (int)bytes.size()});
        }
        for (;;) {
            skip();
            if (parent < 0) return pos == length;
            if (take(',')) {
                skip();
                break;
            }
            Node &container = nodes[parent];
            if (!take(container.kind == Kind::Object ? '}' : ']')) return false;
            parent = container.end;
            container.end = (int)nodes.size;
        }
    }
}

bool parseJson(const std::string &text, JsonValue &out) {
    out.nodes.clear();
    out.bytes.clear();
    if (out.read(text)) return true;
    out.nodes.clear();
    out.bytes.clear();
    return false;
}

} // 命名空间 mss::ui
