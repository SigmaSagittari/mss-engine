#pragma once

#include <string>

#include "ui/internal/review.h"

namespace mss::ui {

// 编码参数须为合法状态。解码校验传输格式和字段范围，局面相容性与操作合法性由会话交给引擎验证。
// 返回含 #e、#p 或 #a 的完整片段。解码失败时输出不可用。
struct Codec {
    struct EditorState {
        int rows, cols, mines;
        Grid<char> layout; // 行优先 0/1 雷图，允许全雷。
    };

    struct PlayState {
        int rows, cols, mines;
        Grid<char> layout; // 行优先 0/1 雷图。未布雷时为空，撤销首击后仍保留已生成的雷图。
        vector<Review::Action> actions; // 包含游标之后可重放的原始操作。
        int cursor; // 已执行操作数。
    };

    struct AnalysisState {
        int rows, cols, mines;
        Grid<char> cells; // 行优先，字符 ?、0 至 8、M、S。
        DynamicBitset flags;
        int opens;
        DynamicBitset candidates; // G 标记独立于格值，可指定数字格双击。
    };

    std::string encode(const EditorState &state);
    std::string encode(const PlayState &state);
    std::string encode(const AnalysisState &state);
    bool decode(const std::string &url, EditorState &state);
    bool decode(const std::string &url, PlayState &state);
    bool decode(const std::string &url, AnalysisState &state);

  private:
    struct Stream;
};

} // 命名空间 mss::ui
