#include "algo/thrp_engine/strategy/nn/network.h"
#include "core/compiler.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>

namespace mss::thrp {

bool Network::load(const unsigned char *bytes, int size, Weights &weights) {
    constexpr int count = 357314;
    if (size != 8 + 2 * count || std::memcmp(bytes, "MSSNN01", 8)) return false;
    weights.values.resize(count);
    for (int i = 0; i < count; ++i) {
        unsigned int half = bytes[8 + 2 * i] | (bytes[9 + 2 * i] << 8);
        unsigned int exponent = (half >> 10) & 31, fraction = half & 1023;
        if (exponent == 31) { weights.values.resize(0); return false; }
        const float value = exponent ? std::bit_cast<float>(((exponent + 112) << 23) | (fraction << 13)) : fraction * 0x1p-24f;
        weights.values[i] = half & 32768 ? -value : value;
    }
    return true;
}

struct Network::Workspace {
    // 每张特征图留一圈零，卷积可按固定偏移访问边缘。
    using Map = float[18 * 18][64];
    struct Maps {
        Map image, hidden, temp, next;

        Maps() : image{}, hidden{}, temp{}, next{} {}
    } maps;
    struct Candidates {
        NetworkFeatures::Input input;
        NetworkFeatures::State state;
        vector<Move> moves;
        vector<float> scores;
    } candidates;
};

MSS_NOINLINE Network::Workspace &Network::getWorkspace() {
    static thread_local Workspace workspace;
    return workspace;
}

bool Network::rank(Position::State &position, Position::Pool &positions, const DynamicBitset &flags, int spent,
        const Position::ProbabilityResult &probability, const vector<int> &requested, const std::function<const Weights *()> &loadWeights, vector<Candidate> &ranked) {
    Workspace::Candidates &candidates = getWorkspace().candidates;
    NetworkFeatures::Input &input = candidates.input;
    vector<Move> &moves = candidates.moves;
    vector<float> &scores = candidates.scores;
    const int count = NetworkFeatures().build(position, positions, flags, spent, probability, true, moves, input, candidates.state);
    int n = 0;
    bool selected[256]{};
    for (int i = 0; i < (int)requested.size; ++i) selected[requested[i]] = true;
    for (int i = 0; i < (int)moves.size; ++i) {
        if (!input.alive[i] || (requested.size && !selected[moves[i].cell])) continue;
        moves[n] = moves[i];
        input.features[n++] = input.features[i];
    }
    ranked.resize(n);
    if (!n) return true;
    if (count == 1) {
        ranked[0] = {moves[0], std::numeric_limits<float>::quiet_NaN()};
        return true;
    }
    const Weights *weights = loadWeights ? loadWeights() : nullptr;
    if (!weights) { ranked.resize(0); return false; }
    moves.resize(n);
    input.features.resize(n);
    score(*weights, input, moves, scores);
    for (int i = 0; i < n; ++i) ranked[i] = {moves[i], scores[i]};
    std::sort(ranked.data, ranked.data + ranked.size, [](const Candidate &a, const Candidate &b) {
        if (a.score != b.score) return a.score > b.score;
        if (a.move.cell != b.move.cell) return a.move.cell < b.move.cell;
        return a.move.addFlags < b.move.addFlags;
    });
    return true;
}

void Network::score(const Weights &weights, const NetworkFeatures::Input &input, const vector<Move> &moves, vector<float> &scores) {
    Workspace::Maps &maps = getWorkspace().maps;
    Workspace::Map &image = maps.image, &h = maps.hidden, &temp = maps.temp, &next = maps.next;
    const float *cursor = weights.values.data;
    auto silu = [](float v) { return v / (1.f + std::exp(-v)); };
    auto at = [](int cell) { return 19 + cell + (cell / 16) * 2; };
    for (int cell = 0; cell < 256; ++cell)
        for (int p = 0; p < 20; ++p) image[at(cell)][p] = input.planes[p][cell / 16][cell % 16];
    auto conv = [&](const Workspace::Map &src, Workspace::Map &dst, int channels, bool activate) {
        const float *bias = cursor + 9 * channels * 64;
        for (int row = 0; row < 16; ++row) for (int col = 0; col < 16; col += 4) {
            float sums[4][64];
            for (int k = 0; k < 4; ++k) std::copy_n(bias, 64, sums[k]);
            const float *w = cursor;
            for (int y = 0; y < 3; ++y) for (int x = 0; x < 3; ++x) {
                const int base = (row + y) * 18 + col + x;
                for (int c = 0; c < channels; ++c, w += 64)
                    for (int k = 0; k < 4; ++k) {
                        const float v = src[base + k][c];
                        for (int o = 0; o < 64; ++o) sums[k][o] += v * w[o];
                    }
            }
            for (int k = 0; k < 4; ++k) {
                float *out = dst[19 + row * 18 + col + k];
                for (int o = 0; o < 64; ++o) out[o] = activate ? silu(sums[k][o]) : sums[k][o];
            }
        }
        cursor = bias + 64;
    };
    auto pool = [&](float *g) {
        std::fill_n(g, 64, 0.f);
        std::copy_n(h[19], 64, g + 64);
        for (int cell = 0; cell < 256; ++cell) for (int c = 0; c < 64; ++c) {
            const float v = h[at(cell)][c];
            g[c] += v;
            g[64 + c] = std::max(g[64 + c], v);
        }
        for (int c = 0; c < 64; ++c) g[c] /= 256;
    };
    auto dense = [](const float *w, const float *in, int count, float *out) {
        std::copy_n(w + count * 64, 64, out);
        for (int i = 0; i < count; ++i)
            for (int j = 0; j < 64; ++j) out[j] += in[i] * w[i * 64 + j];
    };
    float global[128], context[64];
    conv(image, h, 20, true);
    for (int block = 0; block < 4; ++block) {
        if (block == 2) {
            pool(global);
            dense(cursor, global, 128, context);
            cursor += 129 * 64;
            for (int cell = 0; cell < 256; ++cell)
                for (int c = 0; c < 64; ++c) h[at(cell)][c] += context[c];
        }
        conv(h, temp, 64, true);
        conv(temp, next, 64, false);
        for (int cell = 0; cell < 256; ++cell) {
            const int p = at(cell);
            for (int c = 0; c < 64; ++c) h[p][c] = silu(h[p][c] + next[p][c]);
        }
    }
    pool(global);
    const float *open = cursor, *chord = open + 198 * 64 + 65;
    const Board board(16, 16, 40);
    scores.resize(moves.size);
    for (int i = 0; i < (int)moves.size; ++i) {
        const Move &move = moves[i];
        const NetworkFeatures::Input::Features &f = input.features[i];
        const bool isChord = move.kind == Move::Kind::Chord;
        float fields[456], mid[64];
        std::copy_n(h[at(move.cell)], 64, fields);
        std::copy_n(global, 128, fields + 64);
        if (isChord) {
            const Board::Neighbors &near = board.neighbors()[move.cell];
            for (int part = 0; part < 2; ++part) {
                unsigned int mask = part == 0 ? move.addFlags : f.revealMask;
                float *sum = fields + 192 + part * 128, *maximum = sum + 64;
                std::fill_n(sum, 64, 0.f);
                std::fill_n(maximum, 64, mask ? -std::numeric_limits<float>::infinity() : 0.f);
                for (; mask; mask &= mask - 1) {
                    const float *v = h[at(near.cells[std::countr_zero(mask)])];
                    for (int c = 0; c < 64; ++c) {
                        sum[c] += v[c];
                        maximum[c] = std::max(maximum[c], v[c]);
                    }
                }
            }
            std::copy_n(f.scalars, 4, fields + 448);
            std::copy_n(f.scalars + 5, 4, fields + 452);
        } else std::copy_n(f.scalars, 5, fields + 192);
        const int count = isChord ? 456 : 197;
        const float *head = isChord ? chord : open;
        dense(head, fields, count, mid);
        const float *last = head + (count + 1) * 64;
        float score = last[64];
        for (int c = 0; c < 64; ++c) score += silu(mid[c]) * last[c];
        scores[i] = score;
    }
}

} // 命名空间 mss::thrp
