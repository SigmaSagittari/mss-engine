"""单网结构、D4 变换以及 Exp 和 Ceff 标签。"""
from bisect import bisect_left
from functools import lru_cache

import numpy as np
import torch
from torch import nn

CEFF_THRESHOLDS = (100, 105, 110, 115, 120, 125, 130, 135, 140, 145, 150, 155, 160, 165, 170, 175, 180, 190)
CEFF_POINTS = (0.015, 0.02, 0.03, 0.05, 0.07, 0.1, 0.15, 0.2, 0.3, 0.5, 0.7, 1, 2, 5, 15, 60, 300, 1500)


def transform_cell(t, cell):
    y, x = divmod(cell, 16)
    if t >= 4:
        x = 15 - x
    for _ in range(t % 4):
        y, x = x, 15 - y
    return 16 * y + x


CELLS = np.array([[transform_cell(t, c) for c in range(256)] for t in range(8)])
INVERSE = CELLS.argsort(axis=1)
NEIGHBORS = np.zeros((256, 8), dtype=np.int64)
MASKS = np.zeros((8, 256, 256), dtype=np.uint8)
for _center in range(256):
    _y, _x = divmod(_center, 16)
    _adj = [16 * i + j for i in range(max(0, _y - 1), min(16, _y + 2))
            for j in range(max(0, _x - 1), min(16, _x + 2)) if 16 * i + j != _center]
    NEIGHBORS[_center, :len(_adj)] = _adj
for _t in range(8):
    for _c in range(256):
        _target = CELLS[_t, _c]
        _deg = (3 - int(_c // 16 in (0, 15))) * (3 - int(_c % 16 in (0, 15))) - 1
        _next = NEIGHBORS[_target, :_deg].tolist()
        for _i, _nb in enumerate(NEIGHBORS[_c, :_deg]):
            _j = _next.index(CELLS[_t, _nb])
            MASKS[_t, _c] |= (((np.arange(256) >> _i) & 1) << _j).astype(np.uint8)


def transform_actions(t, cell, add_flags, reveal_mask):
    return CELLS[t, cell], MASKS[t, cell, add_flags], MASKS[t, cell, reveal_mask]


def exp_scores(codes, bv):
    result = np.zeros(len(codes), dtype=np.float64)
    win = (codes != 0) & (codes != 255)
    clicks = codes[win].astype(np.float64)
    result[win] = np.exp2(20.0 * (bv[win] - clicks) / clicks)
    return result


def ceff_value(won, bv, paid):
    if not won or paid <= 0 or bv < paid:
        return 0.0
    percent = 100.0 * bv / paid
    hi = min(bisect_left(CEFF_THRESHOLDS, percent, 1), len(CEFF_THRESHOLDS) - 1)
    lo = hi - 1
    ratio = (percent - CEFF_THRESHOLDS[lo]) / (CEFF_THRESHOLDS[hi] - CEFF_THRESHOLDS[lo])
    return CEFF_POINTS[lo] * (CEFF_POINTS[hi] / CEFF_POINTS[lo]) ** ratio


@lru_cache(maxsize=1)
def _ceff_table():
    table = np.full((256, 256), np.nan)
    table[:, (0, 255)] = 0.0
    return table


def ceff_scores(codes, bv):
    table = _ceff_table()
    values = table[bv, codes]
    missing = np.isnan(values)
    if missing.any():
        encoded = (bv[missing].astype(np.uint16) << 8) | codes[missing]
        for key in np.unique(encoded):
            world_bv, paid = divmod(int(key), 256)
            table[world_bv, paid] = ceff_value(True, world_bv, paid)
        values[missing] = table[bv[missing], codes[missing]]
    return values


class ResidualBlock(nn.Module):
    def __init__(self, width):
        super().__init__()
        self.body = nn.Sequential(
            nn.Conv2d(width, width, 3, padding=1, bias=False), nn.BatchNorm2d(width), nn.SiLU(),
            nn.Conv2d(width, width, 3, padding=1, bias=False), nn.BatchNorm2d(width),
        )

    def forward(self, x):
        return nn.functional.silu(x + self.body(x))


class SingleNet(nn.Module):

    def __init__(self, width=64, blocks=2):
        super().__init__()
        self.width = width
        self.blocks = blocks
        self.stem = nn.Sequential(nn.Conv2d(20, width, 3, padding=1, bias=False), nn.BatchNorm2d(width), nn.SiLU())
        self.first = nn.Sequential(*(ResidualBlock(width) for _ in range(blocks)))
        self.context = nn.Linear(2 * width, width)
        self.last = nn.Sequential(*(ResidualBlock(width) for _ in range(blocks)))
        self.register_buffer("neighbors", torch.tensor(NEIGHBORS), persistent=False)
        self.register_buffer("bits", 2 ** torch.arange(8), persistent=False)
        self.open_head = nn.Sequential(nn.Linear(3 * width + 5, width), nn.SiLU(), nn.Linear(width, 1))
        self.chord_head = nn.Sequential(nn.Linear(7 * width + 8, width), nn.SiLU(), nn.Linear(width, 1))

    @staticmethod
    def pool_board(h):
        return torch.cat((h.mean((2, 3)), h.amax((2, 3))), dim=1)

    def pool_neighbors(self, h, mask):
        include = (mask[:, None].bitwise_and(self.bits) != 0)[:, :, None]
        maximum = h.masked_fill(~include, -torch.inf).amax(1)
        return (h * include).sum(1), torch.where(mask[:, None] != 0, maximum, 0)

    def embedding(self, x):
        h = self.first(self.stem(x))
        h = self.last(h + self.context(self.pool_board(h))[:, :, None, None])
        return h.flatten(2).transpose(1, 2), self.pool_board(h)

    def open_scores(self, center, global_, scalar):
        return self.open_head(torch.cat((center, global_, scalar[:, :5].to(center.dtype)), 1)).flatten()

    def chord_scores(self, center, global_, added, opened, scalar):
        fields = torch.cat((scalar[:, :4], scalar[:, 5:]), 1).to(center.dtype)
        return self.chord_head(torch.cat((center, global_, *added, *opened, fields), 1)).flatten()

    def forward(self, x, board, cell, scalars, add, reveal, opens, chords):
        h, g = self.embedding(x)
        center = h[board, cell]
        logits = center.new_empty(cell.numel())
        if opens.numel():
            logits[opens] = self.open_scores(center[opens], g[board[opens]], scalars[opens])
        if chords.numel():
            near = h[board[chords, None], self.neighbors[cell[chords]]]
            logits[chords] = self.chord_scores(
                center[chords], g[board[chords]],
                self.pool_neighbors(near, add[chords]),
                self.pool_neighbors(near, reveal[chords]),
                scalars[chords],
            )
        return logits.float()


def infer_shape(state):
    width = int(state["stem.0.weight"].shape[0])
    blocks = sum(k.startswith("first.") and k.endswith(".body.0.weight") for k in state)
    return width, blocks


def load_policy(checkpoint, device="cpu"):
    saved = torch.load(checkpoint, map_location="cpu", weights_only=True)
    state = saved["model"] if isinstance(saved, dict) and "model" in saved else saved
    width, blocks = infer_shape(state)
    net = SingleNet(width, blocks)
    net.load_state_dict(state)
    if device != "cpu":
        net = net.to(device=device, memory_format=torch.channels_last)
    return net
