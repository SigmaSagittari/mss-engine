"""读取 C++ 自对弈样本，蒸馏并发布单网。"""
import argparse
import math
from pathlib import Path
import struct
import time

import numpy as np
import torch
import torch.nn.functional as F

from export_onnx import finite_snapshot, publish_model
from model import INVERSE, SingleNet, load_policy, transform_actions


CANDIDATE = np.dtype([
    ("kind", "u1"), ("cell", "<u2"), ("add", "u1"), ("remove", "u1"),
    ("reveal", "u1"), ("alive", "u1"), ("scalar", "<f4", (9,)), ("logits", "<f4"),
])
BOARD = np.dtype([
    ("packed", "u1", (256,)), ("continuous", "<f2", (2, 256)), ("globals", "<f2", (4,)),
])
HEADER = struct.Struct("<II")
BINARY_PLANES = np.array([
    [(code & 15) == channel for channel in range(11)] + [bool(code & bit) for bit in (16, 32, 64)]
    for code in range(128)
], dtype=np.float16)


def records(path):
    with path.open("rb") as source:
        while header := source.read(HEADER.size):
            if len(header) != HEADER.size:
                raise ValueError(f"truncated distillation header: {path}")
            count, chosen = HEADER.unpack(header)
            if not chosen < count <= 65535:
                raise ValueError(f"invalid distillation candidate count or choice: {path}")
            size = BOARD.itemsize + count * CANDIDATE.itemsize
            data = source.read(size)
            if len(data) != size:
                raise ValueError(f"truncated distillation record: {path}")
            yield count, chosen, data


def read_samples(path):
    states = candidates = 0
    for count, _, _ in records(path):
        states += 1
        candidates += count
    if not states:
        raise ValueError(f"no distillation samples: {path}")

    packed = np.empty((states, 256), dtype=np.uint8)
    continuous = np.empty((states, 2, 256), dtype=np.float16)
    global_values = np.empty((states, 4), dtype=np.float16)
    arms = np.empty(candidates, dtype=CANDIDATE)
    offsets = np.empty(states + 1, dtype=np.int64)
    choices = np.empty(states, dtype=np.int64)
    offsets[0] = 0
    for i, (count, choice, data) in enumerate(records(path)):
        board = np.frombuffer(data, BOARD, 1)[0]
        packed[i] = board["packed"]
        continuous[i] = board["continuous"]
        global_values[i] = board["globals"]
        current = np.frombuffer(data, CANDIDATE, count, BOARD.itemsize)
        kinds = current["kind"]
        if (np.any((kinds != 1) & (kinds != 3)) or np.any(current["cell"] >= 256)
                or np.any(current["alive"] > 1) or not current["alive"][choice]
                or not np.isfinite(current["logits"]).all()):
            raise ValueError(f"invalid distillation candidates at record {i}: {path}")
        offsets[i + 1] = offsets[i] + count
        arms[offsets[i]:offsets[i + 1]] = current
        choices[i] = choice
    return (packed, continuous, global_values), arms, offsets, choices


def gpu(values):
    return torch.from_numpy(np.ascontiguousarray(values)).cuda()


def unpack_planes(boards, rows, lookup, pixels=None):
    packed, continuous, global_values = (gpu(values[rows]) for values in boards)
    if pixels is not None:
        packed = packed.gather(1, pixels)
        continuous = continuous.gather(2, pixels[:, None, :].expand(-1, 2, -1))
    binary = lookup[packed.long()]
    continuous = continuous.transpose(1, 2)
    global_planes = global_values[:, None, :].expand(-1, 256, -1)
    image = torch.cat((binary[:, :, :12], continuous[:, :, :1], binary[:, :, 12:],
                       continuous[:, :, 1:], global_planes), dim=2)
    return image.reshape(-1, 16, 16, 20).permute(0, 3, 1, 2)


def iter_batches(data, order, batch_size, symmetry=None):
    boards, arms, offsets, choices = data
    lookup = gpu(BINARY_PLANES)
    inverse = torch.as_tensor(INVERSE, device="cuda") if symmetry is not None else None

    for start in range(0, len(order), batch_size):
        rows = order[start:start + batch_size]
        starts = offsets[rows]
        lengths = offsets[rows + 1] - starts
        packed = np.cumsum(lengths) - lengths
        board = np.repeat(np.arange(len(rows)), lengths)
        index = np.arange(len(board)) + (starts - packed)[board]
        selected = arms[index]
        cells, add, reveal = selected["cell"], selected["add"], selected["reveal"]
        pixels = None
        if symmetry is not None:
            transforms = symmetry[rows]
            pixels = inverse[gpu(transforms)]
            cells, add, reveal = transform_actions(transforms[board], cells, add, reveal)

        inputs = (unpack_planes(boards, rows, lookup, pixels), gpu(board),
                  gpu(cells.astype(np.int64)), gpu(selected["scalar"]), gpu(add.astype(np.int64)),
                  gpu(reveal.astype(np.int64)), gpu(np.flatnonzero(selected["kind"] == 1)),
                  gpu(np.flatnonzero(selected["kind"] == 3)))
        yield inputs, gpu(selected["alive"] != 0), gpu(selected["logits"]), gpu(packed + choices[rows])


def group_log_softmax(values, live, board, zero):
    masked = values.masked_fill(~live, -torch.inf)
    maximum = zero.new_full(zero.shape, -torch.inf).scatter_reduce(0, board, masked, "amax")
    centered = masked - maximum[board]
    normalizer = zero.scatter_add(0, board, centered.exp()).log()
    return (centered - normalizer[board]).masked_fill(~live, 0.0)


def distill_loss(student, teacher, live, board, zero, temperature=2.0):
    s_lp = group_log_softmax(student / temperature, live, board, zero)
    t_lp = group_log_softmax(teacher / temperature, live, board, zero)
    kl = (t_lp.exp() * (t_lp - s_lp)).sum() * (temperature ** 2) / len(zero)
    weight = live.float()
    count = zero.scatter_add(0, board, weight)
    diff = student - teacher
    mean = zero.scatter_add(0, board, diff * weight) / count
    centered = diff - mean[board]
    huber = (F.smooth_l1_loss(centered, torch.zeros_like(centered), reduction="none") * weight / count[board]).sum()
    return kl + 0.5 * huber / len(zero)


@torch.inference_mode()
def evaluate(student, data, batch_size):
    student.eval()
    total_loss = matches = states = 0
    order = np.arange(len(data[3]))
    for inputs, live, teacher, chosen in iter_batches(data, order, batch_size):
        board = inputs[1]
        with torch.autocast("cuda", dtype=torch.bfloat16):
            pred = student(*inputs)
        zero = pred.new_zeros(len(chosen))
        total_loss += float(distill_loss(pred, teacher, live, board, zero)) * len(chosen)
        scores = pred.masked_fill(~live, -torch.inf)
        highest = zero.new_full(zero.shape, -torch.inf).scatter_reduce(0, board, scores, "amax")
        idx = torch.arange(len(scores), device=pred.device)
        best = chosen.new_full(chosen.shape, len(scores)).scatter_reduce(
            0, board, idx.masked_fill(scores != highest[board], len(scores)), "amin")
        matches += int((best == chosen).sum())
        states += len(chosen)
    return dict(loss=total_loss / states, top1=matches / states, states=states)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sample-dir", type=Path, required=True)
    parser.add_argument("--out-dir", type=Path, required=True)
    parser.add_argument("--name", required=True)
    parser.add_argument("--width", type=int, default=64)
    parser.add_argument("--blocks", type=int, default=2)
    parser.add_argument("--warm-start", type=Path, default=None)
    parser.add_argument("--epochs", type=int, default=16)
    parser.add_argument("--batch-size", type=int, default=256)
    parser.add_argument("--lr", type=float, default=1e-3)
    args = parser.parse_args()
    if args.epochs <= 0 or args.batch_size <= 0:
        parser.error("epochs and batch size must be positive")

    torch.set_num_threads(2)
    torch.backends.cudnn.allow_tf32 = True
    torch.manual_seed(291613)
    train = read_samples(args.sample_dir / "train.bin")
    validation = read_samples(args.sample_dir / "validation.bin")
    count = len(train[3])
    print(f"Loaded {count} training and {len(validation[3])} validation states", flush=True)
    if args.warm_start:
        student = load_policy(args.warm_start, device="cuda")
    else:
        student = SingleNet(args.width, args.blocks).to(device="cuda", memory_format=torch.channels_last)
    optimizer = torch.optim.AdamW(student.parameters(), lr=args.lr, weight_decay=0.01, fused=True)
    rng = np.random.default_rng(291613)
    total_steps = args.epochs * math.ceil(count / args.batch_size)
    best = None
    best_loss = math.inf
    started = time.perf_counter()
    step = 0
    for epoch in range(1, args.epochs + 1):
        student.train()
        symmetry = (np.arange(count) + epoch - 1) % 8
        for inputs, live, teacher, chosen in iter_batches(train, rng.permutation(count), args.batch_size, symmetry):
            step += 1
            scale = min(1.0, step / 200.0) * (0.1 + 0.9 * (1.0 + math.cos(math.pi * step / total_steps)) / 2.0)
            optimizer.param_groups[0]["lr"] = args.lr * scale
            optimizer.zero_grad(set_to_none=True)
            with torch.autocast("cuda", dtype=torch.bfloat16):
                pred = student(*inputs)
            loss = distill_loss(pred, teacher, live, inputs[1], pred.new_zeros(len(chosen)))
            loss.backward()
            optimizer.step()
        metrics = evaluate(student, validation, args.batch_size)
        if math.isfinite(metrics["loss"]) and metrics["loss"] < best_loss:
            state = finite_snapshot(student)
            if state is not None:
                best_loss = metrics["loss"]
                best = dict(model=state, epoch=epoch, validation=metrics)
        print(f"epoch {epoch}/{args.epochs} val_loss={metrics['loss']:.4f} top1={metrics['top1']:.4f} "
              f"({time.perf_counter() - started:.1f}s)", flush=True)
    boards, arms, offsets, choices = validation
    images = unpack_planes(boards, slice(min(len(choices), 8)), gpu(BINARY_PLANES)).cpu().numpy()
    positions = []
    for i in range(len(images)):
        row = arms[offsets[i]:offsets[i + 1]]
        positions.append((images[i], row["cell"], row["scalar"], row["add"], row["reveal"]))
    publish_model(best, args.out_dir, args.name, validation_positions=positions)


if __name__ == "__main__":
    main()
