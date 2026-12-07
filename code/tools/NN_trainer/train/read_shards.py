"""读取并校验 THRPNN1 单块分片和历史合并文件。"""
import math
import os
from pathlib import Path
import struct
import zlib

import numpy as np


HISTORICAL_COLUMNS = (0, 1, 2, 3, 5, 6, 7, 8, 9)


def _iter_blocks(path):
    """Stream-decompress one or more concatenated THRPNN1 blocks from a file."""
    with Path(path).open("rb") as f:
        blocks = 0
        while True:
            header = f.read(16)
            if not header:
                if not blocks:
                    raise ValueError(f"missing THRPNN1 block in {path}")
                break
            if len(header) != 16:
                raise ValueError(f"truncated THRPNN1 header in {path}")
            magic, length, crc = struct.unpack_from("<8sII", header)
            if magic != b"THRPNN1\0":
                raise ValueError(f"unsupported shard magic in {path}: {magic!r}")
            decomp = zlib.decompressobj()
            raw = bytearray()
            while not decomp.eof:
                buf = f.read(65536)
                if not buf:
                    raise ValueError(f"truncated zlib stream in {path}")
                raw.extend(decomp.decompress(buf))
            raw.extend(decomp.flush())
            if decomp.unused_data:
                f.seek(-len(decomp.unused_data), os.SEEK_CUR)
            if len(raw) != length or zlib.crc32(raw) != crc:
                raise ValueError(f"corrupted THRPNN1 block in {path}")
            blocks += 1
            yield raw


def read_shard(path):
    """Yield decoded sample dicts from a single shard or merged multi-block THRPNN1 file."""
    for raw in _iter_blocks(path):
        count, = struct.unpack_from("<I", raw)
        if not 1 <= count <= 64:
            raise ValueError(f"invalid THRPNN1 block record count in {path}")
        offset = 4

        def take(dtype, *shape):
            nonlocal offset
            array = np.frombuffer(raw, dtype, math.prod(shape), offset).reshape(shape)
            offset += array.nbytes
            return array

        for _ in range(count):
            lo, hi, game, paid, bv = struct.unpack_from("<QQQ2H", raw, offset)
            offset += 28
            kind, cell, add, remove, n = struct.unpack_from("<BHBBH", raw, offset)
            offset += 7
            view = take("u1", 256)
            arms = take(np.dtype([
                ("kind", "u1"), ("cell", "<u2"), ("add", "u1"),
                ("remove", "u1"), ("reveal", "u1"), ("alive", "?"),
            ]), n)
            anchors = np.flatnonzero(
                (arms["kind"] == kind) & (arms["cell"] == cell) &
                (arms["add"] == add) & (arms["remove"] == remove)
            )
            if len(anchors) != 1:
                raise ValueError("missing or duplicate anchor move")
            row = dict(
                gameSeed=f"{hi:016x}{lo:016x}",
                gameOrdinal=game,
                paid=paid,
                gameBV=bv,
                anchor=int(anchors[0]),
                anchorMove=(kind, cell, add, remove),
                view=view,
                kinds=arms["kind"],
                cells=arms["cell"],
                add_flags=arms["add"],
                remove_flags=arms["remove"],
                reveal_mask=arms["reveal"],
                alive=arms["alive"],
            )
            enumerated, budget, maps, calls = struct.unpack_from("<BIII", raw, offset)
            offset += 13
            if enumerated not in (0, 1) or not 0 < maps <= calls <= budget:
                raise ValueError("invalid CRN sampler counts")
            world_bv = take("u1", maps)
            wins, losses, mean = np.empty(n, "<u4"), np.empty(n, "<u4"), np.empty(n, "<f8")
            outcomes = []
            total = longest = 0
            for i in range(n):
                won, lost, score = struct.unpack_from("<IId", raw, offset)
                offset += 16
                used = won + lost
                if used > maps or (used and not row["alive"][i]):
                    raise ValueError("invalid CRN arm length")
                wins[i], losses[i], mean[i] = won, lost, score
                codes = take("u1", used)
                if np.any((codes != 255) & (codes > world_bv[:used])):
                    raise ValueError("CRN outcome exceeds its world BV")
                outcomes.append(codes)
                total += used
                longest = max(longest, used)
            if total != calls or longest != maps:
                raise ValueError("inconsistent CRN call count")
            row.update(
                enumerated=bool(enumerated), budget=budget, maps=maps, calls=calls,
                world_bv=world_bv, wins=wins, losses=losses, mean=mean, outcomes=tuple(outcomes),
            )
            size, = struct.unpack_from("<I", raw, offset)
            offset += 4
            end = offset + size
            if end > len(raw):
                raise ValueError("truncated policy feature block")
            if size == (20 * 256 + n * 9) * 4:
                row.update(planes=take("<f4", 20, 16, 16), scalar=take("<f4", n, 9))
            elif size == (24 * 256 + n * 14) * 4:
                row.update(planes=take("<f4", 24, 16, 16)[:20],
                           scalar=take("<f4", n, 14)[:, HISTORICAL_COLUMNS])
            else:
                raise ValueError(f"invalid training feature block in {path}: {size} bytes")
            yield row
        if offset != len(raw):
            raise ValueError(f"unexpected trailing bytes in {path}")


def resolve_files(path_or_dir):
    p = Path(path_or_dir)
    if p.is_file():
        return [p]
    files = sorted(path for path in p.glob("*.bin") if path.is_file())
    if not files:
        raise FileNotFoundError(f"no THRPNN1 .bin files in {p}")
    return files
