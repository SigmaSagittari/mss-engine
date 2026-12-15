"""从 W64-B2 冠军检查点导出供桌面与 Wasm 共用的无头小端 FP32 权重。"""
import argparse
from pathlib import Path

import torch

from model import load_policy


def export(checkpoint, destination):
    net = load_policy(checkpoint).float().eval()
    if (net.width, net.blocks) != (64, 2):
        raise ValueError("expected W64-B2")
    data = bytearray()

    def append(tensor):
        data.extend(tensor.detach().numpy().astype("<f4").tobytes())

    def conv(layer, bn):
        scale = bn.weight / torch.sqrt(bn.running_var + bn.eps)
        weight = layer.weight * scale[:, None, None, None]
        append(weight.permute(2, 3, 1, 0))
        append(bn.bias - bn.running_mean * scale)

    def dense(layer):
        append(layer.weight.T)
        append(layer.bias)

    with torch.no_grad():
        conv(net.stem[0], net.stem[1])
        for group in (net.first, net.last):
            if group is net.last:
                dense(net.context)
            for block in group:
                conv(block.body[0], block.body[1])
                conv(block.body[3], block.body[4])
        for head in (net.open_head, net.chord_head):
            dense(head[0])
            dense(head[2])
    if len(data) != 357314 * 4 or not torch.isfinite(torch.frombuffer(data, dtype=torch.float32)).all():
        raise ValueError("invalid W64 weights")
    destination.write_bytes(data)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("checkpoint", type=Path)
    parser.add_argument("destination", type=Path)
    args = parser.parse_args()
    export(args.checkpoint, args.destination)
