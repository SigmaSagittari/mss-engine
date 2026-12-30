"""导出桌面与 Wasm 共用的小端权重（code/ui/web/network.bin）。保留离线 W64 FP32 输出。"""
import argparse
import io
import json
import math
from pathlib import Path
import struct
import zipfile

import numpy as np
import torch

CEFF_THRESHOLDS = (100, 105, 110, 115, 120, 125, 130, 135, 140, 145, 150, 155, 160, 165, 170, 175, 180, 190)
CEFF_POINTS = (0.015, 0.02, 0.03, 0.05, 0.07, 0.1, 0.15, 0.2, 0.3, 0.5, 0.7, 1, 2, 5, 15, 60, 300, 1500)


def infer_shape(params):
    width = int(params["stem.0.weight"].shape[0])
    blocks = sum(k.startswith("first.") and k.endswith(".body.0.weight") for k in params)
    return width, blocks


def state(source):
    saved = torch.load(source, map_location="cpu", weights_only=True)
    return saved.get("model", saved)


def encode(params, width, blocks, *, physics=False, conditional=False):
    # 卷积折叠 BN，按核行、核列、输入通道、输出通道排列。
    tensors = []

    def take(key, shape):
        x = params[key].float()
        if x.shape != shape:
            raise ValueError(f"{key}: expected {shape}, got {x.shape}")
        return x

    def conv(prefix, index, channels):
        name = f"{prefix}.{index+1}."
        scale = take(name+"weight", (width,)) / torch.sqrt(take(name+"running_var", (width,)) + 1e-5)
        weight = take(f"{prefix}.{index}.weight", (width, channels, 3, 3)) * scale[:, None, None, None]
        tensors.extend((weight.permute(2, 3, 1, 0), take(name+"bias", (width,)) - take(name+"running_mean", (width,))*scale))

    def dense(name, inputs, outputs, bias=True):
        tensors.append(take(name+".weight", (outputs, inputs)).T)
        if bias:
            tensors.append(take(name+".bias", (outputs,)))

    def block(prefix):
        conv(prefix+".body", 0, width)
        conv(prefix+".body", 3, width)

    if physics:
        conv("body", 0, 20)
        for i in range(blocks):
            block(f"body.{3+i}")
        dense("head.0", 68, 96)
        dense("head.2", 96, 2)
    else:
        conv("stem", 0, 20)
        for group in ("first", "last"):
            if group == "last":
                dense("context", 2*width, width)
            for i in range(blocks):
                block(f"{group}.{i}")
        for head, inputs in (("open_head", 3*width+5), ("chord_head", 7*width+8)):
            dense(head+".0", inputs, width)
            dense(head+".2", width, 1)
        if conditional:
            for name in ("cond_context", "cond_open", "cond_chord"):
                dense(name, 3, 2*width, False)
    return np.concatenate([x.numpy().ravel() for x in tensors])


def export(checkpoint, destination):
    """仅供离线单网工具读取独立的 .f32 文件。"""
    params = state(checkpoint)
    if infer_shape(params) != (64, 2) or "cond_context.weight" in params:
        raise ValueError("expected unconditional W64-B2")
    data = encode(params, 64, 2)
    if len(data) != 357314 or not np.isfinite(data).all():
        raise ValueError("invalid W64 weights")
    destination.write_bytes(data.astype("<f4").tobytes())


def bundle(checkpoint, archive, destination, *, objective="ceff", a0=0.10):
    saved = torch.load(checkpoint, map_location="cpu", weights_only=True)
    params = saved["model"]
    width, blocks = infer_shape(params)
    if (width, blocks) not in ((64, 2), (96, 4)) or saved["lambda_bounds"] != {"low": .15, "high": 1.20}:
        raise ValueError("expected conditional W64-B2 or W96-B4 with bounds 0.15..1.20")
    main = encode(params, width, blocks, conditional=True)
    with zipfile.ZipFile(archive) as z:
        helper = encode(state(io.BytesIO(z.read("physics.pt"))), 32, 2, physics=True)
        cal = json.loads(z.read("calib.json"))["slopes"]
    scale = np.array([(r["lam"], r["c"]) for r in cal], dtype="<f4")
    if (len(scale) < 2 or not np.isfinite(scale).all() or not (scale[:, 1] > 0).all()
            or not (np.diff(scale[:, 0]) > 0).all() or not np.array_equal(scale[[0,-1], 0], np.float32([.15, 1.20]))):
        raise ValueError("invalid slope calibration")
    # 固化训练所用的右端点与对数斜率。最后一段也适用于超出表格的输入。
    x = torch.tensor(CEFF_THRESHOLDS, dtype=torch.float32)/100
    if objective == "exp":
        flags, param = 2, float(a0)
        slope = torch.full_like(x[1:], 20.0 * math.log(2.0))
    else:
        flags, param = 1, .16
        slope = torch.diff(torch.tensor(CEFF_POINTS).log())/torch.diff(x)
    curve = torch.stack((x[1:], slope), 1).numpy().astype("<f4")
    weights = np.concatenate((main, helper)).astype("<f2")
    if not np.isfinite(weights).all():
        raise ValueError("non-finite FP16 weights")
    # 版本 03，标志位 1 为 CEFF 查表偏置，2 为 EXP 固定斜率加截距，两段长度以 FP16 计。两张表用 FP32。
    header = struct.pack("<8s6If", b"MSSNN03", width, blocks, flags, len(main), len(helper), len(scale), param)
    destination.write_bytes(header + scale.tobytes() + curve.tobytes() + weights.tobytes())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("checkpoint", type=Path)
    parser.add_argument("destination", type=Path)
    parser.add_argument("--archive", type=Path, help="含 physics.pt 和 calib.json 的训练结果包")
    parser.add_argument("--objective", choices=["ceff", "exp"], default="ceff")
    parser.add_argument("--a0", type=float, default=0.10)
    args = parser.parse_args()
    torch.set_num_threads(1)
    if args.archive:
        bundle(args.checkpoint, args.archive, args.destination, objective=args.objective, a0=args.a0)
    elif args.destination.suffix == ".bin":
        parser.error("network.bin requires --archive")
    else:
        export(args.checkpoint, args.destination)
