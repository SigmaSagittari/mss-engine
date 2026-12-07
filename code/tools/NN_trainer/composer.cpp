#include "composer.h"

#include "core/assert.h"

#include <charconv>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <limits>
#include <locale>
#include <string>
#include <string_view>

namespace mss::nn_trainer {

struct CompositeJson {
    std::string_view input;

    CompositeJson(std::string_view input) : input(input) {}

    void whitespace() {
        const std::size_t first = input.find_first_not_of(" \r\n\t");
        input.remove_prefix(first == std::string_view::npos ? input.size() : first);
    }

    bool consume(std::string_view token) {
        whitespace();
        if (!input.starts_with(token)) return false;
        input.remove_prefix(token.size());
        return true;
    }

    void expect(std::string_view token) { assert_(consume(token), "合成策略 JSON 字段或分隔符无效"); }

    unsigned int hex4() {
        unsigned int value = 0;
        assert_(input.size() >= 4, "JSON Unicode 转义不完整");
        const char *end = input.data() + 4;
        const std::from_chars_result read = std::from_chars(input.data(), end, value, 16);
        assert_(read.ec == std::errc{} && read.ptr == end, "JSON Unicode 转义无效");
        input.remove_prefix(4);
        return value;
    }

    void unicode(std::string &out) {
        unsigned int value = hex4();
        if (value >= 0xd800 && value <= 0xdbff) {
            assert_(input.starts_with("\\u"), "JSON Unicode 代理对不完整");
            input.remove_prefix(2);
            const unsigned int low = hex4();
            assert_(low >= 0xdc00 && low <= 0xdfff, "JSON Unicode 低代理无效");
            value = 0x10000 + ((value - 0xd800) << 10) + low - 0xdc00;
        }
        assert_(value != 0 && (value < 0xd800 || value > 0xdfff), "JSON 路径含无效字符");
        if (value <= 0x7f) out.push_back((char)value);
        else if (value <= 0x7ff) {
            out.push_back((char)(0xc0 | (value >> 6)));
            out.push_back((char)(0x80 | (value & 63)));
        } else if (value <= 0xffff) {
            out.push_back((char)(0xe0 | (value >> 12)));
            out.push_back((char)(0x80 | ((value >> 6) & 63)));
            out.push_back((char)(0x80 | (value & 63)));
        } else {
            out.push_back((char)(0xf0 | (value >> 18)));
            out.push_back((char)(0x80 | ((value >> 12) & 63)));
            out.push_back((char)(0x80 | ((value >> 6) & 63)));
            out.push_back((char)(0x80 | (value & 63)));
        }
    }

    std::string string() {
        expect("\"");
        std::string result;
        while (!input.empty()) {
            const char ch = input.front();
            input.remove_prefix(1);
            if (ch == '"') return result;
            assert_((unsigned char)ch >= 32, "JSON 字符串含原始控制字符");
            if (ch != '\\') result.push_back(ch);
            else {
                assert_(!input.empty(), "JSON 字符串转义不完整");
                const char code = input.front();
                input.remove_prefix(1);
                if (code == 'u') unicode(result);
                else if (code == '"' || code == '\\' || code == '/') result.push_back(code);
                else if (code == 'b') result.push_back('\b');
                else if (code == 'f') result.push_back('\f');
                else if (code == 'n') result.push_back('\n');
                else if (code == 'r') result.push_back('\r');
                else if (code == 't') result.push_back('\t');
                else assert_(false, "JSON 字符串转义无效");
            }
        }
        assert_(false, "JSON 字符串不完整");
        __builtin_unreachable();
    }

    float number() {
        whitespace();
        const std::string_view token = input.substr(0, input.find_first_of(",} \r\n\t"));
        const std::string_view digits = token.starts_with('-') ? token.substr(1) : token;
        const auto digit = [](char ch) { return ch >= '0' && ch <= '9'; };
        assert_(!digits.empty() && digit(digits.front()), "策略数字无效");
        assert_(digits.front() != '0' || digits.size() == 1 || !digit(digits[1]), "策略数字含前导零");
        const std::size_t point = token.find('.');
        if (point != std::string_view::npos)
            assert_(point + 1 < token.size() && digit(token[point + 1]), "策略小数点后缺少数字");
        float result;
        const char *end = token.data() + token.size();
        const std::from_chars_result read = std::from_chars(token.data(), end, result);
        assert_(read.ec == std::errc{} && read.ptr == end && std::isfinite(result), "策略数字无效");
        input.remove_prefix(token.size());
        return result;
    }

    std::filesystem::path modelPath() {
        const std::string value = string();
        return std::filesystem::path(std::u8string(value.begin(), value.end()));
    }

    void path(std::ostream &out, const std::filesystem::path &file) {
        const std::u8string utf8 = file.u8string();
        out.put('"');
        for (char8_t byte : utf8) {
            if (byte == '"' || byte == '\\') out << '\\' << (char)byte;
            else if (byte < 32) {
                constexpr char hex[] = "0123456789abcdef";
                out << "\\u00" << hex[byte >> 4] << hex[byte & 15];
            } else out.put((char)byte);
        }
        out.put('"');
    }
};

struct CompositeFiles {
    SingleNet resolve(const std::filesystem::path &path) {
        assert_(!path.empty() && std::filesystem::is_regular_file(path), "策略模型路径必须指向现有文件");
        const std::filesystem::path absolute = std::filesystem::absolute(path);
        const std::ifstream input(absolute, std::ios::binary);
        assert_((bool)input, "策略模型不可读");
        return SingleNet(absolute);
    }

    void validate(const CombineParams &params) {
        assert_(params.alpha >= 0 && params.alpha <= 1 && std::isfinite(params.tau) && params.tau >= 0, "双网合成参数无效");
    }
};

CompositePolicy Composer::compose(const SingleNet &net, const CombineParams &strategy) {
    return {strategy, CompositeFiles().resolve(net.onnx), {}};
}

CompositePolicy Composer::compose(const SingleNet &nn1, const SingleNet &nn2, const CombineParams &strategy) {
    CompositeFiles files;
    files.validate(strategy);
    return {strategy, files.resolve(nn1.onnx), files.resolve(nn2.onnx)};
}

CompositePolicy Composer::read(const std::filesystem::path &file) {
    std::ifstream input(file, std::ios::binary);
    assert_((bool)input, "无法读取策略 JSON");
    const std::string contents{std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    CompositeJson json(contents);
    std::filesystem::path first, second;
    CombineParams strategy(1, 0, false);
    unsigned int fields = 0, settings = 0;
    json.expect("{");
    do {
        const std::string key = json.string();
        json.expect(":");
        if (key == "strategy") {
            assert_(!(fields & 1), "重复的合成参数");
            fields |= 1;
            json.expect("{");
            do {
                const std::string parameter = json.string();
                json.expect(":");
                if (parameter == "alpha" && !(settings & 1)) {
                    strategy.alpha = json.number();
                    settings |= 1;
                } else if (parameter == "tau" && !(settings & 2)) {
                    strategy.tau = json.number();
                    settings |= 2;
                } else if (parameter == "d4" && !(settings & 4)) {
                    strategy.d4 = json.consume("true");
                    if (!strategy.d4) json.expect("false");
                    settings |= 4;
                } else assert_(false, "合成参数字段未知或重复");
            } while (json.consume(","));
            json.expect("}");
        } else if (key == "nn1" && !(fields & 2)) {
            fields |= 2;
            first = json.modelPath();
            assert_(!first.empty(), "主网路径为空");
        } else if (key == "nn2" && !(fields & 4)) {
            fields |= 4;
            if (!json.consume("null")) {
                second = json.modelPath();
                assert_(!second.empty(), "第二网路径为空");
            }
        } else assert_(false, "策略字段未知或重复");
    } while (json.consume(","));
    json.expect("}");
    json.whitespace();
    assert_(json.input.empty() && fields == 7 && (settings & 4) && (second.empty() || settings == 7), "合成策略 JSON 字段不全");
    const std::filesystem::path directory = std::filesystem::absolute(file).parent_path();
    const SingleNet net(directory / first);
    if (second.empty()) return compose(net, strategy);
    return compose(net, SingleNet(directory / second), strategy);
}

void Composer::write(const CompositePolicy &policy, const std::filesystem::path &file) {
    CompositeFiles files;
    const SingleNet first = files.resolve(policy.nn1.onnx);
    const bool paired = policy.nn2.hasValue();
    std::filesystem::path second;
    if (paired) {
        files.validate(policy.strategy);
        second = files.resolve(policy.nn2->onnx).onnx;
    }
    if (std::filesystem::exists(file))
        assert_(!std::filesystem::equivalent(file, first.onnx) && (!paired || !std::filesystem::equivalent(file, second)), "策略 JSON 输出不能覆盖模型");
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    assert_((bool)out, "无法打开策略 JSON 输出");
    out.imbue(std::locale::classic());
    out << std::setprecision(std::numeric_limits<float>::max_digits10) << "{\"strategy\":{\"d4\":" << (policy.strategy.d4 ? "true" : "false");
    if (std::isfinite(policy.strategy.alpha)) out << ",\"alpha\":" << policy.strategy.alpha;
    if (std::isfinite(policy.strategy.tau)) out << ",\"tau\":" << policy.strategy.tau;
    out << "},\"nn1\":";
    CompositeJson json("");
    json.path(out, first.onnx);
    out << ",\"nn2\":";
    if (paired) json.path(out, second);
    else out << "null";
    out << "}\n";
    out.close();
    assert_((bool)out, "策略 JSON 写入失败");
}

} // 命名空间 mss::nn_trainer
