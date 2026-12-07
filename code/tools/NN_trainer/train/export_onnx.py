"""校验和发布同一最佳 epoch 的 PyTorch 与部署模型。"""
from datetime import datetime
import json
import os
from pathlib import Path
import tempfile
import time

import numpy as np
import onnx
import onnxruntime
import torch

from model import load_policy


class SplitNoJava(torch.nn.Module):
    def __init__(self, policy):
        super().__init__()
        self.policy = policy

    def forward(self, image, board, cell, scalars, add, reveal, opens, chords):
        p = self.policy
        h, g = p.embedding(image)
        flat = h.reshape(-1, h.shape[-1])

        def centers(indices):
            pos = board.index_select(0, indices)
            at = cell.index_select(0, indices)
            return pos, at, flat.index_select(0, 256 * pos + at), g.index_select(0, pos)

        _, _, center, global_ = centers(opens)
        open_scores = p.open_scores(center, global_, scalars.index_select(0, opens))
        pos, at, center, global_ = centers(chords)
        indices = p.neighbors.index_select(0, at) + 256 * pos[:, None]
        nearby = flat.index_select(0, indices.flatten()).reshape(-1, 8, h.shape[-1])

        def pool(mask):
            included = (mask != 0)[:, :, None]
            highest = nearby.masked_fill(~included, -torch.inf).amax(1)
            return (nearby * included).sum(1), torch.where(included.any(1), highest, 0)

        chord_scores = p.chord_scores(center, global_, pool(add), pool(reveal), scalars.index_select(0, chords))
        return open_scores.float(), chord_scores.float()


def deployment_inputs(inputs):
    image, board, cell, scalars, add, reveal, opens, chords = inputs
    bits = 1 << torch.arange(8)
    add_mask = (add[chords, None].bitwise_and(bits) != 0).to(torch.uint8)
    reveal_mask = (reveal[chords, None].bitwise_and(bits) != 0).to(torch.uint8)
    return image, board, cell, scalars, add_mask, reveal_mask, opens, chords


def example(boards, count, open_count):
    image = torch.zeros((boards, 20, 16, 16), dtype=torch.float16)
    image[:, 9] = 1
    image[:, 9, 0, 0] = 0
    image[:, 0, 0, 0] = 1
    image[:, 12] = 0.25
    image[:, 16] = 3 / 216
    image[:, 17] = 200 / 216
    scalars = torch.zeros((count, 9), dtype=torch.float16)
    scalars[:open_count, 1:3] = 1
    scalars[:open_count, 4] = 0.75
    scalars[open_count:, 0] = 1
    scalars[open_count:, 1:3] = 2
    scalars[open_count:, 5:9] = 0.25
    add = torch.zeros(count, dtype=torch.int64)
    reveal = torch.zeros(count, dtype=torch.int64)
    add[open_count:] = 1
    reveal[open_count:] = 6
    indices = torch.arange(count)
    return (image, indices % boards, 17 * (indices + 1), scalars,
            add, reveal, torch.arange(open_count), torch.arange(open_count, count))


def validation_batch(positions):
    image, cells, scalars, add, reveal = zip(*positions)
    board = np.repeat(np.arange(len(positions), dtype=np.int64), [len(row) for row in cells])
    scalar = np.concatenate(scalars).astype(np.float16)
    return tuple(torch.from_numpy(value) for value in (
        np.stack(image).astype(np.float16), board, np.concatenate(cells).astype(np.int64), scalar,
        np.concatenate(add).astype(np.int64), np.concatenate(reveal).astype(np.int64),
        np.flatnonzero(scalar[:, 0] == 0), np.flatnonzero(scalar[:, 0] == 1),
    ))


def export_split_fp16(checkpoint, out_path, positions):
    policy = load_policy(checkpoint, device="cpu").half().eval()
    model = SplitNoJava(policy).eval()
    inputs = ("image", "board", "cell", "scalars", "add", "reveal", "opens", "chords")
    outputs = ["open_logits", "chord_logits"]
    args = deployment_inputs(example(2, 5, 3))
    axes = {
        "image": {0: "positions"},
        "board": {0: "arms"},
        "cell": {0: "arms"},
        "scalars": {0: "arms"},
        "add": {0: "chord_arms"},
        "reveal": {0: "chord_arms"},
        "opens": {0: "open_arms"},
        "chords": {0: "chord_arms"},
        "open_logits": {0: "open_arms"},
        "chord_logits": {0: "chord_arms"},
    }
    out_path = Path(out_path)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    torch.onnx.export(model, args, str(out_path), input_names=list(inputs), output_names=outputs,
                      opset_version=18, dynamo=False, dynamic_axes=axes)
    graph = onnx.load(out_path)
    onnx.checker.check_model(graph)
    forbidden = {"NonZero", "ScatterND", "ScatterElements"}
    if found := forbidden.intersection(node.op_type for node in graph.graph.node):
        raise ValueError(f"forbidden dynamic ops in ONNX graph: {sorted(found)}")
    options = onnxruntime.SessionOptions()
    options.intra_op_num_threads = 1
    session = onnxruntime.InferenceSession(str(out_path), options, providers=["CPUExecutionProvider"])
    cases = [example(2, 5, 3), example(1, 2, 0), example(3, 7, 7)]
    if positions:
        cases.append(validation_batch(positions))
    with torch.inference_mode():
        for reference_inputs in cases:
            logits = policy(*reference_inputs)
            expected = (logits[reference_inputs[6]], logits[reference_inputs[7]])
            deployment = deployment_inputs(reference_inputs)
            actual = session.run(outputs, {name: value.numpy() for name, value in zip(inputs, deployment, strict=True)})
            for want, got in zip(expected, actual, strict=True):
                if not torch.isfinite(want).all() or not np.isfinite(got).all():
                    raise ValueError("non-finite FP16 deployment logits")
                np.testing.assert_allclose(got, want.numpy(), rtol=0.02, atol=0.02)


def finite_weights(state):
    return all(torch.isfinite(value).all() for value in state.values())


def finite_snapshot(model):
    state = {key: value.detach().to("cpu", copy=True) for key, value in model.state_dict().items()}
    return state if finite_weights(state) else None


def install_new(source, destination):
    if os.name == "nt":
        source.rename(destination)
    else:
        os.link(source, destination)


def undo_install(source, destination):
    if os.name == "nt":
        destination.rename(source)
    else:
        destination.unlink()


def publish_pair(weights, onnx_path, pt, deployed):
    if deployed.exists():
        raise FileExistsError(deployed)
    install_new(weights, pt)
    try:
        install_new(onnx_path, deployed)
    except BaseException:
        undo_install(weights, pt)
        raise
    print(json.dumps({"weights": str(pt), "onnx": str(deployed)}), flush=True)


def publish_model(checkpoint, directory, name, *, validation_positions=()):
    """发布同一 epoch 的权重和部署模型。校验位置按盘面、格号、标量、补旗、揭格提供。"""
    if checkpoint is None or not finite_weights(checkpoint["model"]):
        raise RuntimeError("no valid validation checkpoint")
    if not name or Path(name).name != name or "/" in name or "\\" in name:
        raise ValueError("name must be a file name")
    directory = directory.resolve()
    directory.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".single-net-", dir=directory) as stage:
        weights = Path(stage) / "model.pt"
        onnx_path = Path(stage) / "model.onnx"
        torch.save(checkpoint, weights)
        export_split_fp16(weights, onnx_path, tuple(validation_positions))
        while True:
            stem = name + datetime.now().strftime("_%Y%m%d_%H%M%S")
            pt = directory / (stem + ".pt")
            deployed = directory / (stem + ".onnx")
            try:
                publish_pair(weights, onnx_path, pt, deployed)
            except FileExistsError:
                time.sleep(0.05)
                continue
            return
