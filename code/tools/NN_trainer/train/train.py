"""按 Exp 或 Ceff 训练 THRPNN1 样本并发布单网。"""
import argparse
from dataclasses import dataclass
from itertools import combinations
import json
import math
from pathlib import Path
import time

import numpy as np
import torch
import torch.nn.functional as F

from export_onnx import finite_snapshot, publish_model
from model import INVERSE, SingleNet, ceff_scores, exp_scores, load_policy, transform_actions
from read_shards import read_shard, resolve_files

EPS = 1e-8


@dataclass
class Position:
    image: np.ndarray
    cell: np.ndarray
    add: np.ndarray
    reveal: np.ndarray
    scalar: np.ndarray
    leader: int
    regret: np.ndarray
    seed: str
    pairs: tuple


def pair_weights(gap, se, denom):
    z = gap / (np.nan_to_num(se, nan=np.inf) + EPS)
    relative = np.clip(gap / denom, 0.0, 1.0)
    return np.tanh(z.clip(0.0) / 2.0) * (0.25 + 0.75 * relative)


def make_pairs(leader, gap, se, n, shared, denom, returns, exact_single):
    left = np.full(len(n), leader, dtype=np.int64)
    right = np.arange(len(n), dtype=np.int64)
    eff_se = np.zeros_like(se) if exact_single else se
    w = pair_weights(gap, eff_se, denom)
    short = (shared <= 4) & (gap > 0)
    w[short] = np.maximum(w[short], 0.15)
    target = np.where(gap > 0, 1.0, 0.5)
    w = np.where((w == 0) & (shared > 0), 0.015, w)
    leader_prefix = np.r_[0.0, np.cumsum(returns[leader])][shared]
    unresolved = (shared <= 4) & (gap == 0) & (leader_prefix == 0) & (returns[leader].mean() > 0)
    w[unresolved | (shared == 0)] = 0.0
    w[leader] = 0.0
    w /= max(float(w.sum()), EPS)

    top = np.argsort(-n, kind="stable")[:8]
    head = []
    for a, b in combinations(top, 2):
        count = int(min(n[a], n[b]))
        if count == 0:
            continue
        fa, fb = returns[a][:count], returns[b][:count]
        if count <= 4 and returns[leader].mean() > 0 and not (fa.any() or fb.any()):
            continue
        diff = fa - fb
        mean = diff.mean()
        err = diff.std(ddof=1) / math.sqrt(count) if count > 1 else (0.0 if exact_single else math.inf)
        hw = max(float(pair_weights(abs(mean), err, denom)), 0.015)
        head.append((a, b, 0.5 + 0.5 * np.sign(mean), hw))
    if head:
        a, b, t, hw = np.asarray(head).T
        left = np.r_[left, a.astype(np.int64)]
        right = np.r_[right, b.astype(np.int64)]
        target = np.r_[target, t]
        w = np.r_[w, hw / hw.sum()]
    w /= max(float(w.sum()), EPS)
    return left, right, target.astype("f4"), w.astype("f4")


def build_position(row, objective):
    live = row["alive"]
    image = row["planes"].copy()
    scalar = row["scalar"][live]
    bv = row["world_bv"]
    codes = [row["outcomes"][i] for i in np.flatnonzero(live)]
    n = np.fromiter(map(len, codes), dtype=np.int64)
    scorer = exp_scores if objective == "exp" else ceff_scores
    returns = [scorer(arm, bv[:cnt]) for arm, cnt in zip(codes, n)]
    means = np.array([v.mean() if len(v) else -np.inf for v in returns])
    if objective == "exp":
        eligible = np.flatnonzero(n == bv.size)
        leader = int(eligible[means[eligible].argmax()])
    else:
        # Prevent short-prefix winner's curse on heavy-tailed Ceff.
        min_n = min(max(64, int(0.1 * n.max())), int(n.max()))
        eligible = np.flatnonzero(n >= min_n)
        leader = int(eligible[means[eligible].argmax()])

    shared = np.minimum(n[leader], n)
    gap = np.full(len(n), np.nan)
    se = np.full(len(n), np.nan)
    for arm in np.flatnonzero(shared):
        cnt = int(shared[arm])
        diff = returns[leader][:cnt] - returns[arm][:cnt]
        gap[arm] = diff.mean()
        if cnt > 1:
            se[arm] = diff.std(ddof=1) / math.sqrt(cnt)
    denom = means[leader] + EPS
    pairs = make_pairs(leader, gap, se, n, shared, denom, returns, row["enumerated"] and bv.size == 1)
    regret = np.maximum(0.0, gap) / denom
    return Position(
        image, row["cells"][live].astype(int), row["add_flags"][live].copy(),
        row["reveal_mask"][live].copy(), scalar, leader, regret,
        row["gameSeed"], pairs,
    )


def load_shards(directory, objective):
    paths = resolve_files(directory)
    positions, seeds, enum_count, rollouts = [], set(), 0, 0
    for path in paths:
        for row in read_shard(path):
            positions.append(build_position(row, objective))
            seeds.add(row["gameSeed"])
            enum_count += int(row["enumerated"])
            rollouts += int(row["calls"])
    info = dict(files=len(paths), samples=len(positions), uniqueGameSeeds=len(seeds),
                enumerated=enum_count, rollouts=rollouts)
    return positions, seeds, info


def batch_inputs(chunk, transforms=None):
    images, cells, flags, reveals, scalars, pairs = [], [], [], [], [], []
    offset = 0
    for i, p in enumerate(chunk):
        if transforms is None:
            images.append(p.image)
            c, a, r = p.cell, p.add, p.reveal
        else:
            t = transforms[i]
            images.append(p.image.reshape(20, 256)[:, INVERSE[t]].reshape(20, 16, 16))
            c, a, r = transform_actions(t, p.cell, p.add, p.reveal)
            l, k, y, w = p.pairs
            pairs.append((l + offset, k + offset, y, w))
        cells.append(c)
        flags.append(a)
        reveals.append(r)
        scalars.append(p.scalar)
        offset += len(c)
    lengths = [len(c) for c in cells]
    scalar = np.concatenate(scalars)

    def gpu(arr, memory_format=torch.preserve_format):
        return torch.from_numpy(np.ascontiguousarray(arr)).to("cuda", memory_format=memory_format)

    inputs = (
        gpu(np.stack(images), torch.channels_last),
        gpu(np.repeat(np.arange(len(chunk)), lengths)),
        gpu(np.concatenate(cells)),
        gpu(scalar),
        gpu(np.concatenate(flags).astype("int64")),
        gpu(np.concatenate(reveals).astype("int64")),
        gpu(np.flatnonzero(scalar[:, 0] == 0)),
        gpu(np.flatnonzero(scalar[:, 0] == 1)),
    )
    labels = tuple(gpu(np.concatenate(col)) for col in zip(*pairs))
    return inputs, labels, lengths


@torch.inference_mode()
def validate(net, positions, batch_size):
    net.eval()
    rows = []
    for start in range(0, len(positions), batch_size):
        chunk = positions[start:start + batch_size]
        inputs, _, lengths = batch_inputs(chunk)
        with torch.autocast("cuda", dtype=torch.bfloat16):
            logits = net(*inputs).cpu().numpy()
        if not np.isfinite(logits).all():
            return dict(top1=0.0, top3=0.0, regret=math.inf)
        for pos, pred in zip(chunk, np.split(logits, np.cumsum(lengths)[:-1])):
            # 验证只比较有配对结果的候选，每个根仍贡献一次。
            labeled = np.flatnonzero(np.isfinite(pos.regret))
            best = labeled[np.argsort(-pred[labeled], kind="stable")[:3]]
            rows.append((float(best[0] == pos.leader), float(pos.regret[best[0]]), float(pos.leader in best)))
    arr = np.asarray(rows, dtype=np.float64)
    return dict(top1=float(arr[:, 0].mean()), top3=float(arr[:, 2].mean()), regret=float(arr[:, 1].mean()))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--shards", type=Path, required=True)
    parser.add_argument("--objective", choices=("exp", "ceff"), default="exp")
    parser.add_argument("--width", type=int, default=64)
    parser.add_argument("--blocks", type=int, default=2)
    parser.add_argument("--warm-start", type=Path, default=None)
    parser.add_argument("--epochs", type=int, default=48)
    parser.add_argument("--batch-size", type=int, default=48)
    parser.add_argument("--lr", type=float, default=5e-4)
    parser.add_argument("--seed", type=int, default=20261204)
    parser.add_argument("--out-dir", type=Path, required=True)
    parser.add_argument("--name", required=True)
    args = parser.parse_args()

    torch.set_num_threads(2)
    torch.backends.cudnn.allow_tf32 = True
    torch.manual_seed(args.seed)
    rng = np.random.default_rng(args.seed)

    if args.epochs <= 0 or args.batch_size <= 0:
        parser.error("epochs and batch size must be positive")
    positions, seeds, info = load_shards(args.shards, args.objective)
    print("loaded", json.dumps(info), flush=True)
    shuffled = rng.permutation(sorted(seeds))
    if len(shuffled) < 2:
        parser.error("training and validation require at least two game seeds")
    cut = int(len(shuffled) * 0.9)
    train_seeds = set(shuffled[:cut])
    train_set = [p for p in positions if p.seed in train_seeds]
    val_set = [p for p in positions if p.seed not in train_seeds]

    if args.warm_start:
        net = load_policy(args.warm_start, device="cuda")
    else:
        net = SingleNet(args.width, args.blocks).to(device="cuda", memory_format=torch.channels_last)

    optimizer = torch.optim.AdamW(net.parameters(), lr=args.lr, weight_decay=0.01, fused=True)
    steps = math.ceil(len(train_set) / args.batch_size)
    warm_steps = max(1, min(2 * steps, args.epochs * steps // 4))
    total_steps = args.epochs * steps
    warm = torch.optim.lr_scheduler.LinearLR(optimizer, start_factor=1.0 / warm_steps, total_iters=max(1, warm_steps - 1))
    cosine = torch.optim.lr_scheduler.CosineAnnealingLR(optimizer, T_max=max(1, total_steps - warm_steps), eta_min=1e-5)

    best_regret = math.inf
    best = None
    start = time.perf_counter()
    for epoch in range(1, args.epochs + 1):
        net.train()
        order = rng.permutation(len(train_set))
        for first in range(0, len(order), args.batch_size):
            chunk = [train_set[i] for i in order[first:first + args.batch_size]]
            inputs, (left, right, target, weight), _ = batch_inputs(chunk, rng.integers(8, size=len(chunk)))
            optimizer.zero_grad(set_to_none=True)
            with torch.autocast("cuda", dtype=torch.bfloat16):
                logits = net(*inputs)
            errors = F.binary_cross_entropy_with_logits(logits[left] - logits[right], target, reduction="none")
            loss = (errors * weight).sum() / args.batch_size
            loss.backward()
            torch.nn.utils.clip_grad_norm_(net.parameters(), 5.0)
            optimizer.step()
            step = (epoch - 1) * steps + first // args.batch_size + 1
            (warm if step < warm_steps else cosine).step()
        val_m = validate(net, val_set, args.batch_size)
        regret = val_m["regret"]
        if math.isfinite(regret) and regret < best_regret:
            state = finite_snapshot(net)
            if state is not None:
                best_regret = regret
                best = dict(model=state, epoch=epoch, objective=args.objective, validation=val_m)
        print(f"epoch {epoch}/{args.epochs} regret={regret:.5f} top1={val_m['top1']:.4f} "
              f"({time.perf_counter() - start:.1f}s)", flush=True)

    validation_positions = ((pos.image, pos.cell, pos.scalar, pos.add, pos.reveal) for pos in val_set[:8])
    publish_model(best, args.out_dir, args.name, validation_positions=validation_positions)


if __name__ == "__main__":
    main()
