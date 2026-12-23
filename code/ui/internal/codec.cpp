#include "ui/internal/codec.h"

#include <algorithm>
#include <bit>
#include <limits>

#include "algo/thrp_engine/base/topology.h"

namespace mss::ui {

// 32 位闭区间，乘除用 64 位。读写共享每次缩区间和归一化，解码时同步核对规范尾码。
struct Codec::Stream {
    const std::string *input;
    std::string output;
    bool reading, valid;
    unsigned low, high, code, pending;
    long long offset, written;
    int follow;

    Stream(char mode)
        : input(nullptr), output("#"), reading(false), valid(true), low(0), high(~0u), code(0), pending(0),
          offset(0), written(0), follow(0) {
        output += mode;
    }

    Stream(const std::string &text, char mode) : Stream(mode) {
        input = &text;
        reading = true;
        if (text.size() < 4 || text[0] != '#' || text[1] != mode || text.size() % 4 == 3) valid = false;
        for (int i = 0; i < 32; ++i) code = (code << 1) | bit();
    }

    unsigned bit() {
        const long long index = 2 + offset / 6;
        const int shift = 5 - (int)(offset++ % 6);
        if (index >= (long long)input->size()) return 0;
        const char c = (*input)[index];
        int value = 0;
        if (c >= 'A' && c <= 'Z') value = c - 'A';
        else if (c >= 'a' && c <= 'z') value = c - 'a' + 26;
        else if (c >= '0' && c <= '9') value = c - '0' + 52;
        else if (c == '-') value = 62;
        else if (c == '_') value = 63;
        else valid = false;
        return (value >> shift) & 1;
    }

    void emit(unsigned value) {
        pending = (pending << 1) | value;
        if (++written % 6) return;
        const char c = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_"[pending];
        if (reading && (output.size() >= input->size() || (*input)[output.size()] != c)) valid = false;
        output += c;
        pending = 0;
    }

    void flush(unsigned value) {
        emit(value);
        while (follow) {
            emit(value ^ 1);
            --follow;
        }
    }

    bool finish() {
        ++follow;
        flush(low >= 0x40000000u);
        while (written % 8) emit(0);
        while (written % 6) emit(0);
        return valid && (!reading || input->size() == output.size());
    }

    int target(int total) const {
        return (int)((((unsigned long long)(code - low) + 1) * total - 1) / ((unsigned long long)high - low + 1));
    }

    void interval(int start, int count, int total) {
        const unsigned long long range = (unsigned long long)high - low + 1;
        high = low + (unsigned)(range * (start + count) / total) - 1;
        low += (unsigned)(range * start / total);
        for (;;) {
            if ((low ^ high) < 0x80000000u) flush(low >> 31);
            else if (low >= 0x40000000u && high < 0xc0000000u) {
                ++follow;
                low -= 0x40000000u;
                high -= 0x40000000u;
                code -= 0x40000000u;
            } else break;
            low <<= 1;
            high = (high << 1) | 1;
            if (reading) code = (code << 1) | bit();
        }
    }

    int uniform(int total, int value) {
        const int result = reading ? target(total) : value;
        interval(result, 1, total);
        return result;
    }

    int natural(int value) {
        const unsigned x = (unsigned)value + 1;
        const int width = std::bit_width(x) - 1;
        int bits = 0;
        while (uniform(2, bits < width)) {
            if (++bits > 31) {
                valid = false;
                return 0;
            }
        }
        unsigned result = 1;
        while (bits) result = (result << 1) | uniform(2, (x >> --bits) & 1);
        if (result > 0x80000000u) valid = false;
        return (int)(result - 1);
    }

    unsigned long long word(unsigned long long value) {
        unsigned long long result = 0;
        for (int shift = 48; shift >= 0; shift -= 16)
            result = (result << 16) | uniform(65536, (value >> shift) & 65535);
        return result;
    }

    int preset(int rows, int cols, int mines) const {
        if (rows == 9 && cols == 9 && mines == 10) return 0;
        if (rows == 16 && cols == 16 && mines == 40) return 1;
        if (rows == 16 && cols == 30 && mines == 99) return 2;
        return 3;
    }

    template <class State> bool header(const State &src, State &dst) {
        return valid && uniform(2, 1) == 1 && dimensions(src, dst);
    }

    template <class State> bool dimensions(const State &src, State &dst) {
        const int id = uniform(4, preset(src.rows, src.cols, src.mines));
        if (id == 3) {
            dst.rows = uniform(100, src.rows - 1) + 1;
            dst.cols = uniform(100, src.cols - 1) + 1;
            dst.mines = uniform(dst.rows * dst.cols + 1, src.mines);
            return valid && preset(dst.rows, dst.cols, dst.mines) == 3;
        }
        dst.rows = id == 0 ? 9 : 16;
        dst.cols = id == 0 ? 9 : id == 1 ? 16 : 30;
        dst.mines = id == 0 ? 10 : id == 1 ? 40 : 99;
        return valid;
    }

    bool choose(int &left, int &ones, bool value) {
        const int zeros = left - ones;
        const bool selected = reading ? target(left) >= zeros : value;
        if ((selected && !ones) || (!selected && !zeros)) {
            valid = false;
            return false;
        }
        interval(selected ? zeros : 0, selected ? ones : zeros, left);
        ones -= selected;
        --left;
        return selected;
    }

    bool layout(const Grid<char> &src, Grid<char> &dst, int rows, int cols, int mines) {
        if (reading) dst.resize(rows, cols, 0);
        int left = rows * cols;
        for (int i = 0; left && valid; ++i) {
            const bool mine = choose(left, mines, !reading && src[0][i]);
            if (reading) dst[0][i] = mine;
        }
        return valid;
    }

    int symbol(const int *freq, int size, int value) {
        int total = 0;
        for (int i = 0; i < size; ++i) total += freq[i];
        int start = 0;
        const int rank = reading ? target(total) : 0;
        int i = 0;
        while (reading ? start + freq[i] <= rank : i < value) start += freq[i++];
        interval(start, freq[i], total);
        return i;
    }

    bool flags(const Grid<char> &cells, int hidden, const DynamicBitset &src, DynamicBitset &dst) {
        const int size = cells.rows() * cells.cols();
        if (reading) {
            dst.resize(size);
            dst.clear();
        }
        int count = natural(reading ? 0 : src.popcount());
        if (!valid || count > hidden) return false;
        for (int i = 0; i < size && count; ++i) {
            const char cell = cells[0][i];
            if (cell >= '0' && cell <= '8') continue;
            if (choose(hidden, count, !reading && src.test(i)) && reading) dst.set(i);
        }
        return valid && !count;
    }

    bool analysis(const AnalysisState &src, AnalysisState &dst) {
        // 首位 1 沿用原编码（G 代表隐藏格）。首位 0 时 G 后另存原格值。
        if (!valid) return false;
        const bool overlay = !uniform(2, reading || !src.candidates.popcount());
        if (!dimensions(src, dst)) return false;
        const int size = dst.rows * dst.cols;
        if (reading) {
            dst.cells.resize(dst.rows, dst.cols, '?');
            dst.candidates.resize(size);
            dst.candidates.clear();
        }
        const char *alphabet = "?012345678MSG";
        // 上一格是否隐藏作为上下文，连续隐藏区只写一个符号和额外长度。
        int freq[2][13] = {};
        for (int i = 0; i < 2; ++i) std::fill_n(freq[i], 13, 1);
        int hidden = 0, context = 0;
        for (int i = 0; i < size && valid;) {
            const int id = reading ? 0 : (int)(std::find(alphabet, alphabet + 12, src.cells[0][i]) - alphabet);
            if (id == 12) return false;
            const int result = symbol(freq[context], 13, !reading && overlay && src.candidates.test(i) ? 12 : id);
            if (context && !result) return false;
            ++freq[context][result];
            context = result == 0;
            if (!result) {
                int extra = 0;
                if (!reading)
                    while (i + 1 + extra < size && src.cells[0][i + 1 + extra] == '?' &&
                           (!overlay || !src.candidates.test(i + 1 + extra))) ++extra;
                extra = natural(extra);
                if (!valid || extra >= size - i) return false;
                i += extra + 1;
                hidden += extra + 1;
            } else {
                int value = result;
                if (result == 12) {
                    if (reading) dst.candidates.set(i);
                    value = overlay ? uniform(12, id) : 0;
                }
                if (reading) dst.cells[0][i] = alphabet[value];
                hidden += !value || value > 9;
                ++i;
            }
        }
        const Grid<char> &cells = reading ? dst.cells : src.cells;
        if (!flags(cells, hidden, src.flags, dst.flags)) return false;
        dst.opens = natural(src.opens);
        return valid && dst.opens <= (std::numeric_limits<int>::max)() - dst.flags.popcount();
    }

    struct Workspace {
        thrp::Topology topology;
        vector<int> free, centers, flags;
    };

    Workspace &getWorkspace();

    bool replay(Game &game, const PlayState &src, PlayState &dst, int count, bool reuse) {
        using Kind = Review::Action::Kind;
        Workspace &workspace = getWorkspace();
        thrp::Topology &topology = workspace.topology;
        vector<int> &freeCells = workspace.free;
        vector<int> &centers = workspace.centers;
        vector<int> &flagged = workspace.flags;
        topology.reset(dst.rows, dst.cols);
        const int size = dst.rows * dst.cols;
        int weights[4] = {1, 1, 1, 1};
        for (int step = 0; step < count; ++step) {
            if (!valid || game.state() != Game::State::Running) return false;
            freeCells.clear();
            centers.clear();
            flagged.clear();
            const probability::ObservedBoard::CellState *cells = game.position().board.cells[0];
            for (int i = 0; i < size; ++i) {
                if (game.flags().test(i)) flagged.push_back(i);
                else if (!probability::ObservedBoard().isNumber(cells[i])) freeCells.push_back(i);
                else {
                    int flags = 0;
                    bool opens = false;
                    for (int n : topology.adjacent(i)) {
                        if (game.flags().test(n)) ++flags;
                        else if (!probability::ObservedBoard().isNumber(cells[n])) opens = true;
                    }
                    if (opens && flags == probability::ObservedBoard().numberValue(cells[i])) centers.push_back(i);
                }
            }
            const vector<int> *lists[4] = {&freeCells, &centers, &freeCells, &flagged};
            int frequency[4] = {};
            for (int j = 0; j < 4; ++j)
                if (lists[j]->size) frequency[j] = weights[j];
            const int type = reading ? 0 : (int)src.actions[step].kind;
            if (!reading && !frequency[type]) return false;
            const int k = symbol(frequency, 4, type);
            if (++weights[k] == 64)
                for (int &weight : weights) weight = (weight + 1) / 2;
            const vector<int> &list = *lists[k];
            int index = 0;
            if (!reading) {
                const int cell = src.actions[step].cell;
                index = (int)(std::lower_bound(list.data, list.data + list.size, cell) - list.data);
                if (index == list.size || list[index] != cell) return false;
            }
            const int cell = list[uniform((int)list.size, index)];
            const Kind kind = (Kind)k;
            if (!step && !reuse && kind == Kind::Open && dst.firstCell == cell) return false;
            if (reuse && !step) {
                if (kind != Kind::Open) return false;
                dst.firstCell = cell;
                game.generate(cell);
            }
            if (kind == Kind::Open) {
                if (!game.generated() || game.play(cell % dst.cols, cell / dst.cols) < 0) return false;
            } else if (kind == Kind::Chord) {
                if (!game.chord(cell)) return false;
            } else if (kind == Kind::Flag) {
                if (!game.flag(cell)) return false;
            } else if (!game.unflag(cell)) return false;
            if (reading) dst.actions.push_back({kind, cell});
        }
        return valid;
    }

    bool play(const PlayState &src, PlayState &dst) {
        if (!header(src, dst)) return false;
        const int size = dst.rows * dst.cols;
        if (dst.mines == size || src.actions.size > (std::numeric_limits<int>::max)()) return false;
        const int count = natural((int)src.actions.size);
        if (!valid) return false;
        const bool end = uniform(2, src.cursor == count);
        dst.cursor = end ? count : natural(src.cursor);
        if (!end && dst.cursor == count) return false;
        if (!valid || dst.cursor < 0 || dst.cursor > count) return false;
        const Position::Config config{{probability::ShapeSolver::Config::Order::Auto}};
        if (!uniform(2, src.source == PlayState::Source::Seed)) {
            dst.source = PlayState::Source::Editor;
            dst.firstCell = -1;
            if (!layout(src.layout, dst.layout, dst.rows, dst.cols, dst.mines)) return false;
            Game game(reading ? dst.layout : src.layout, config);
            return replay(game, src, dst, count, false);
        }
        dst.source = PlayState::Source::Seed;
        dst.seed = {word(src.seed.lo), word(src.seed.hi)};
        const bool same = !reading && count && src.actions[0].kind == Review::Action::Kind::Open && src.actions[0].cell == src.firstCell;
        const bool reuse = count && uniform(2, same);
        dst.firstCell = -1;
        if (!reuse && uniform(2, src.firstCell >= 0)) dst.firstCell = uniform(size, src.firstCell);
        if (!valid) return false;
        Game game(dst.rows, dst.cols, dst.mines, dst.seed, config);
        if (dst.firstCell >= 0) game.generate(dst.firstCell);
        return replay(game, src, dst, count, reuse);
    }
};

MSS_NOINLINE Codec::Stream::Workspace &Codec::Stream::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

std::string Codec::encode(const EditorState &state) {
    Stream stream('e');
    EditorState out{};
    if (!stream.header(state, out) || !stream.layout(state.layout, out.layout, out.rows, out.cols, out.mines)) return {};
    stream.finish();
    return stream.output;
}

bool Codec::decode(const std::string &url, EditorState &state) {
    Stream stream(url, 'e');
    state.rows = state.cols = state.mines = 0;
    return stream.header(state, state) && stream.layout(state.layout, state.layout, state.rows, state.cols, state.mines) && stream.finish();
}

std::string Codec::encode(const AnalysisState &state) {
    Stream stream('a');
    AnalysisState out{};
    if (!stream.analysis(state, out)) return {};
    stream.finish();
    return stream.output;
}

bool Codec::decode(const std::string &url, AnalysisState &state) {
    Stream stream(url, 'a');
    state.rows = state.cols = state.mines = 0;
    state.opens = 0;
    return stream.analysis(state, state) && stream.finish();
}

std::string Codec::encode(const PlayState &state) {
    Stream stream('p');
    PlayState out{};
    if (!stream.play(state, out)) return {};
    stream.finish();
    return stream.output;
}

bool Codec::decode(const std::string &url, PlayState &state) {
    Stream stream(url, 'p');
    state.rows = state.cols = state.mines = 0;
    state.cursor = 0;
    state.actions.clear();
    state.source = PlayState::Source::Editor;
    state.seed = {};
    state.firstCell = -1;
    Grid<char>().swap(state.layout);
    return stream.play(state, state) && stream.finish();
}

} // 命名空间 mss::ui
