"""DOMSampler 第一代的条件分布训练与独立评估。"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import math
from pathlib import Path
import struct
import subprocess
import threading
import time

import numpy as np
import torch
from torch import nn
from torch.nn import functional as F


BODY = np.arange(100, 176, 5)
THRESHOLDS = np.arange(100, 221, 5)
TEST_THRESHOLDS = np.arange(160, 221, 5)
CACHE = np.dtype([
    ("index", "<u4"), ("prefix", "<u4"), ("order_count", "<u4"), ("mode", "<u4"),
    ("mother_dom", "<u4"), ("mother_bv", "<u4"), ("ways", "<f8"),
    ("order", "u1", 256), ("cells", "u1", 256), ("flags", "u1", 32), ("natural", "<f4", 256),
    ("draws", "<u4", (2, 142)), ("mines", "<u4", (2, 142)),
])


def read_data(cache):
    with cache.open("rb") as stream:
        magic, length = struct.unpack("<8sI", stream.read(12))
    if magic != b"DOMTRN1\0":
        raise ValueError("训练缓存版本不支持")
    return np.memmap(cache, dtype=CACHE, mode="r", offset=12, shape=length)


def split_roots(dataset, data, out, seed):
    path = out / "split.json"
    if path.exists():
        stored = json.loads(path.read_text(encoding="utf-8"))
        return {name: np.asarray(stored[name]) for name in ("train", "val", "test")}
    game_bytes = (dataset / "roots.bin.games").read_bytes()[24:]
    roots_bytes = (dataset / "roots.bin").read_bytes()[9:]
    parent = list(range(len(data)))
    names = {}
    def find(i):
        while parent[i] != i:
            parent[i] = parent[parent[i]]
            i = parent[i]
        return i
    ids = []
    for i in range(len(data)):
        game = game_bytes[16*i:16*i+16]
        mines = roots_bytes[97*i:97*i+32]
        ids.append(game.hex())
        for key in (game, mines):
            match = names.setdefault(key, i)
            parent[find(i)] = find(match)
    groups = {}
    for i in range(len(data)):
        groups.setdefault(find(i), []).append(i)
    def group_key(group):
        return hashlib.sha256(f"DOMSampler split {seed}:{min(ids[i] for i in group)}".encode()).digest()
    wanted = [len(data)*8//10, len(data)//10, len(data)-len(data)*8//10-len(data)//10]
    parts = [[], [], []]
    for group in sorted(groups.values(), key=group_key):
        vacant = [j for j in range(3) if len(parts[j]) + len(group) <= wanted[j]]
        slot = vacant[0] if vacant else max(range(3), key=lambda j: wanted[j] - len(parts[j]))
        parts[slot].extend(group)
    split = {name: np.array(sorted(part), dtype=np.int64) for name, part in zip(("train", "val", "test"), parts)}
    write_json(path, dict(seed=seed, **{key: part.tolist() for key, part in split.items()},
                          game_ids={key: [ids[i] for i in part] for key, part in split.items()}))
    return split


def write_json(path, value):
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2, allow_nan=False), encoding="utf-8")


def features(cells, flags, natural, next_cell, prefix, order_count, ways):
    # 每个平面及标量只依赖当前状态。母图指标留在评估层。
    planes = (cells[:, None, :] == np.arange(12)[None, :, None]).astype(np.float32)
    query = np.zeros_like(natural, dtype=np.float32)
    query[np.arange(len(cells)), next_cell] = 1
    x = np.concatenate((planes, flags[:, None, :], natural[:, None, :], query[:, None, :]), axis=1)
    global_features = np.column_stack((prefix / 256, order_count / 256, np.log(ways) / 100,
                                      (cells <= 8).mean(axis=1))).astype(np.float32)
    return np.ascontiguousarray(x.reshape(-1, 15, 16, 16)), global_features


def cache_features(data):
    row = np.arange(len(data))
    next_cell = data["order"][row, data["prefix"]]
    flags = np.unpackbits(data["flags"], axis=1, bitorder="little")
    return features(data["cells"], flags, data["natural"], next_cell, data["prefix"], data["order_count"], data["ways"])


def label_counts(data, thresholds):
    def accumulate(name):
        values = data[name].astype(np.int64)
        return np.cumsum(values[..., ::-1], axis=-1)[..., ::-1][..., thresholds - 99]
    return accumulate("draws"), accumulate("mines")


class Residual(nn.Module):
    def __init__(self, width):
        super().__init__()
        self.layers = nn.Sequential(nn.Conv2d(width, width, 3, padding=1, bias=False), nn.GroupNorm(8, width),
                                    nn.SiLU(), nn.Conv2d(width, width, 3, padding=1, bias=False),
                                    nn.GroupNorm(8, width))

    def forward(self, x):
        return F.silu(x + self.layers(x))


class Network(nn.Module):
    def __init__(self, width=32, blocks=3):
        super().__init__()
        self.spatial = nn.Sequential(nn.Conv2d(15, width, 3, padding=1), nn.SiLU(),
                                     *(Residual(width) for _ in range(blocks)))
        self.tail = nn.Sequential(nn.Linear(2*width+4, 2*width), nn.SiLU(), nn.Linear(2*width, len(BODY)+2))
        self.branch = nn.Sequential(nn.Linear(3*width+4, 2*width), nn.SiLU(), nn.Linear(2*width, 3))
        normal_survival = np.array([max(0.5*math.erfc((z-154)/(14*math.sqrt(2))), 1e-7) for z in BODY])
        increments = np.diff(-np.log(normal_survival), prepend=0)
        with torch.no_grad():
            bias = np.log(np.expm1(np.r_[increments, 0.9, 0.17]))
            self.tail[-1].bias.copy_(torch.tensor(bias, dtype=torch.float32))
            self.branch[-1].weight.mul_(0.10)
            self.branch[-1].bias.zero_()

    def forward(self, x, global_features, z):
        h = self.spatial(x)
        pooled = torch.cat((h.mean((2,3)), h.amax((2,3)), global_features), 1)
        query = x[:, 14:15, :, :]
        local = (h*query).sum((2,3))
        raw = self.tail(pooled).float()
        rates = F.softplus(raw[:, :len(BODY)])
        start = torch.arange(95, 175, 5, dtype=z.dtype, device=z.device)
        share = ((z[:, None]-start)/5).clamp(0, 1)
        upper = ((z-175)/10).clamp_min(0)
        hazard = rates @ share.T + F.softplus(raw[:, -2:-1])*upper + F.softplus(raw[:, -1:])*upper.square()
        tail_logit = -hazard - torch.log(-torch.expm1(-hazard.clamp_min(1e-7)))
        q_native = (x[:, 13:14]*query).sum((1,2,3))
        q0 = torch.logit(q_native.clamp(1e-6, 1-1e-6))
        coeff = self.branch(torch.cat((pooled, local), 1)).float()
        coord = (z-160)/25
        q_logit = q0[:,None] + coeff[:,0:1] + coeff[:,1:2]*coord + coeff[:,2:3]*coord.square()
        return tail_logit, q_logit


def transform(x, code):
    if code >= 4:
        x = x.transpose(2, 3)
    if code & 1:
        x = x.flip(2)
    if code & 2:
        x = x.flip(3)
    return x


def loss(tail_logit, mine_logit, hits, mines, counts, tail_weight, z):
    survival = hits/counts[:,None]
    tail_term = (F.binary_cross_entropy_with_logits(tail_logit, survival, reduction="none") * tail_weight).mean()
    q_target = mines/hits.clamp_min(1)
    q_weight = (hits/256).sqrt().clamp_max(1.0) * (z >= 140)
    q_term = (F.binary_cross_entropy_with_logits(mine_logit, q_target, reduction="none") * q_weight).sum()
    return tail_term, q_term/q_weight.sum().clamp_min(1)


def train(data, split, args):
    device = torch.device(args.device)
    torch.manual_seed(args.seed)
    torch.set_num_threads(4)
    torch.backends.cudnn.allow_tf32 = True
    rng = np.random.default_rng(args.seed)
    z_np = THRESHOLDS[THRESHOLDS <= args.max_supervised]
    z = torch.as_tensor(z_np, dtype=torch.float32, device=device)
    half_h, half_m = label_counts(data, z_np)
    all_h = half_h.sum(axis=1)
    counts = data["draws"].sum(axis=(1,2)).astype(np.float32)
    train_p = (all_h[split["train"]]/counts[split["train"],None]).mean(axis=0)
    weight = 1/np.sqrt(train_p*(1-train_p)+0.003)
    weight /= weight.mean()
    tw = torch.as_tensor(weight, dtype=torch.float32, device=device)
    x, g = cache_features(data)
    xs = torch.as_tensor(x, device=device).contiguous(memory_format=torch.channels_last)
    gs = torch.as_tensor(g, device=device)
    n = torch.as_tensor(counts, device=device)
    h = torch.as_tensor(all_h, dtype=torch.float32, device=device)
    m = torch.as_tensor(half_m.sum(axis=1), dtype=torch.float32, device=device)
    model = Network(args.width, args.blocks).to(device=device, memory_format=torch.channels_last)
    opt = torch.optim.AdamW(model.parameters(), lr=args.lr, weight_decay=0.012)
    schedule = torch.optim.lr_scheduler.CosineAnnealingLR(opt, args.epochs, eta_min=args.lr*0.07)
    use_amp = device.type == "cuda" and torch.cuda.is_bf16_supported()
    history, best = [], math.inf
    start = time.monotonic()
    name = "full" if args.max_supervised == 220 else f"through-{args.max_supervised}"
    print(f"{name} roots={len(split['train'])}/{len(split['val'])}/{len(split['test'])} "
          f"parameters={sum(p.numel() for p in model.parameters())} device={device}", flush=True)
    def batch_scores(idx, augment=False):
        ix = torch.as_tensor(idx, device=device)
        board = xs[ix]
        if augment:
            board = transform(board, int(rng.integers(8))).contiguous(memory_format=torch.channels_last)
        with torch.autocast(device.type, dtype=torch.bfloat16, enabled=use_amp):
            logits = model(board, gs[ix], z)
        return loss(*logits, h[ix], m[ix], n[ix], tw, z)
    for epoch in range(1,args.epochs+1):
        model.train()
        tr = []
        for batch in np.array_split(rng.permutation(split["train"]), math.ceil(len(split["train"])/args.batch)):
            opt.zero_grad(set_to_none=True)
            pu, qu = batch_scores(batch, True)
            (pu + 0.8*qu).backward()
            nn.utils.clip_grad_norm_(model.parameters(), 3)
            opt.step()
            tr.append(torch.stack((pu.detach(),qu.detach())))
        model.eval()
        with torch.no_grad():
            va = [torch.stack(batch_scores(batch)) for batch in
                  np.array_split(split["val"], math.ceil(len(split["val"])/args.batch))]
        tr_p,tr_q = torch.stack(tr).mean(0).cpu().tolist()
        va_p,va_q = torch.stack(va).mean(0).cpu().tolist()
        ep = dict(epoch=epoch, train_tail=tr_p, train_q=tr_q, val_tail=va_p, val_q=va_q,
                  lr=schedule.get_last_lr()[0], seconds=time.monotonic()-start)
        history.append(ep)
        score = va_p + 0.8*va_q
        if score < best:
            best = score
            torch.save(dict(state=model.state_dict(), width=args.width, blocks=args.blocks,
                            max_supervised=args.max_supervised, epoch=epoch, val_score=score),
                       args.out / f"{name}.pt")
        schedule.step()
        print(f"{name} epoch={epoch}/{args.epochs} train={tr_p:.5f}/{tr_q:.5f} "
              f"val={va_p:.5f}/{va_q:.5f} elapsed={ep['seconds']:.1f}s", flush=True)
        write_json(args.out / f"{name}-history.json", history)



def mother_scores(data, out):
    path = out / "mother-scores.csv"
    if path.exists():
        return np.loadtxt(path, delimiter=",", skiprows=1, dtype=np.int64)
    if not (data["mother_dom"] > 0).all():
        raise ValueError("母图分组需要已有 mother-scores.csv")
    scores = np.column_stack((data["index"], data["mother_dom"], data["mother_bv"]))
    np.savetxt(path, scores, delimiter=",", header="index,dom,bv", comments="", fmt="%d")
    return scores


def float_or_none(a):
    return float(a) if np.isfinite(a) else None


def subgroup_ranges(data, mothers):
    _, md, mb = mothers.T
    floor = 100*mb//md
    reveal = (data["cells"] <= 8).sum(axis=1)/256
    k = data["prefix"]
    return dict(
        mother=[(f"{u}–<{u+5}", (floor>=u)&(floor<u+5)) for u in range(160,185,5)]
               + [("≥185",floor>=185)],
        opened=[("<25%",reveal<.25),("25–<50%",(reveal>=.25)&(reveal<.5)),("≥50%",reveal>=.5)],
        prefix=[("0",k==0),("1–31",(k>=1)&(k<32)),("32–95",(k>=32)&(k<96)),("≥96",k>=96)],
    )


def describe_split(data, indices, mothers):
    row = data[indices]
    n = row["draws"].sum((1,2)).astype(np.int64)
    z = mother_scores_array(mothers[indices])
    k = row["prefix"]
    reveals = 100*(row["cells"]<=8).mean(axis=1)
    hist = row["draws"].sum(axis=(0,1)).astype(np.int64)
    # 子图均值与标准差按已保存的 1pp 档中点计算。
    centers = np.arange(99,241)+0.5
    centers[0] = 100
    child_mean = float(hist @ centers / hist.sum())
    survival, _ = label_counts(row, TEST_THRESHOLDS)
    return dict(roots=len(row), children=int(n.sum()), mother_mean=float(z.mean()), mother_sd=float(z.std()),
                mother_bins=[int(((z>=lo)&(z<lo+5)).sum()) for lo in range(160,205,5)],
                child_mean_approx=child_mean,
                child_sd_approx=float(np.sqrt(hist @ (centers-child_mean)**2/hist.sum())),
                child_hist_1pp=hist.tolist(), reveal_mean=float(reveals.mean()), reveal_sd=float(reveals.std()),
                prefix_mean=float(k.mean()), prefix_sd=float(k.std()), zero_prefix=int((k==0).sum()),
                short_prefix=int(((k>0)&(k<32)).sum()),
                tail_hits=survival.sum((0,1)).tolist())


def mother_scores_array(scores):
    return 100*scores[:,2]/scores[:,1]


def checkpoint(path, device):
    saved = torch.load(path, map_location=device)
    net = Network(saved["width"],saved["blocks"]).to(device=device,memory_format=torch.channels_last)
    net.load_state_dict(saved["state"])
    net.eval()
    return net, {key: value for key,value in saved.items() if key != "state"}


@torch.inference_mode()
def predict(model, x, g, z_values, device):
    device = torch.device(device)
    z = torch.as_tensor(z_values, dtype=torch.float32, device=device)
    tail, q = [], []
    for offset in range(0,len(x),256):
        xb = torch.as_tensor(x[offset:offset+256],device=device).contiguous(memory_format=torch.channels_last)
        gb = torch.as_tensor(g[offset:offset+256],device=device)
        p,u = model(xb,gb,z)
        tail.append(p.sigmoid().cpu().numpy())
        q.append(u.sigmoid().cpu().numpy())
    return np.concatenate(tail), np.concatenate(q)


def measure(observed, prediction, variance=None):
    if not len(observed):
        return dict(roots=0, actual=None, prediction=None, bias=None, mae=None, rmse=None)
    delta = prediction-observed
    mse = np.mean(delta**2)
    result = dict(roots=len(observed), actual=float(observed.mean()), prediction=float(prediction.mean()),
                  bias=float(delta.mean()), mae=float(abs(delta).mean()), rmse=float(np.sqrt(mse)))
    if variance is not None:
        noise = float(variance.mean())
        result.update(mc_noise_rms=math.sqrt(noise),
                      corrected_rmse=math.sqrt(max(0, mse-noise)))
    return result


def threshold_metrics(p,u,hits,mine,n,mode,natural):
    reports = []
    for j,z in enumerate(TEST_THRESHOLDS):
        h, m = hits[:,j], mine[:,j]
        tail = h/n
        p_var = np.where(mode == 1, tail*(1-tail)/np.maximum(n-1,1),0)
        tail_report = measure(tail,p[:,j],p_var)
        tail_report["ratio"] = float_or_none(p[:,j].mean()/tail.mean()) if tail.mean()>0 else None
        valid = h > 0
        enough = (h>=2) | ((mode == 0)&valid)
        q_actual = np.divide(m,h,out=np.zeros_like(n,dtype=float),where=valid)
        q_var = np.where(mode == 1,q_actual*(1-q_actual)/np.maximum(h-1,1),0)
        conditional = measure(q_actual[valid],u[valid,j])
        conditional["enough_for_noise"] = measure(q_actual[enough],u[enough,j],q_var[enough])
        conditional["natural_baseline"] = measure(q_actual[valid],natural[valid])
        # 同时给出高信噪比根上的误差和有监督的实际样本量。
        reliable = h>=20
        conditional["hits_ge_20"] = measure(q_actual[reliable],u[reliable,j],q_var[reliable])
        conditional["hits_ge_20_natural"] = measure(q_actual[reliable],natural[reliable],q_var[reliable])
        edges = np.minimum(9,(u[:,j]*10).astype(np.int64))
        calibration = []
        for b in range(10):
            sel = valid &(edges==b)
            if sel.any():
                calibration.append(dict(bin=b,roots=int(sel.sum()),hits=int(h[sel].sum()),
                                        prediction=float(u[sel,j].mean()),actual=float(q_actual[sel].mean())))
        reports.append(dict(threshold=int(z), n=int(n.sum()), hits=int(h.sum()),
                            hit_roots=int(valid.sum()), mine_hits=int(m.sum()),
                            tail=tail_report, q=conditional, calibration=calibration))
    return reports


def plot_predict(out, all_results):
    from matplotlib import pyplot as plt
    from matplotlib import font_manager
    font = Path("C:/Windows/Fonts/msyh.ttc")
    if font.exists():
        font_manager.fontManager.addfont(font)
        plt.rcParams["font.family"] = font_manager.FontProperties(fname=font).get_name()
    plt.rcParams["axes.unicode_minus"] = False
    full = all_results["full"]["metrics"]["test"]
    short = all_results["through-195"]["metrics"]["test"]
    fig, (tail, error) = plt.subplots(2,1,figsize=(10,7),sharex=True)
    z = TEST_THRESHOLDS
    tail.plot(z,[p["tail"]["actual"] for p in full],"ko-",label="MC")
    for name,series,c in (("全门槛",full,"#126b93"),("只监督到 195%",short,"#bd5529")):
        tail.plot(z,[p["tail"]["prediction"] for p in series],"o-",label=name,color=c)
        error.plot(z,[p["tail"]["ratio"] or np.nan for p in series],"o-",label=name,color=c)
    tail.set(yscale="log",ylabel="P(ZNT > z)",title="独立测试集 · 根等权尾概率")
    error.axhline(1,color="#627687",linestyle="--")
    error.set(xlabel="ZNT 门槛（%）",ylabel="预测 / MC")
    for ax in (tail,error):
        ax.legend()
        ax.grid(alpha=.3)
    fig.tight_layout()
    fig.savefig(out/"test-tail.png",dpi=160)
    plt.close(fig)
    fig, axes = plt.subplots(3,5,figsize=(14,8),sharex=True,sharey=True)
    for ax,row in zip(axes.flat,full):
        c = row["calibration"]
        ax.plot([0,1],[0,1],"--",color="#8194a2")
        ax.scatter([b["prediction"] for b in c],[b["actual"] for b in c],
                   s=[12+2*math.sqrt(b["roots"]) for b in c],color="#14769e")
        ax.set(xlim=(0,1),ylim=(0,1),title=f'>{row["threshold"]}% · {row["hit_roots"]} 根')
        ax.grid(alpha=.25)
    for ax in axes.flat[len(full):]:
        ax.set_visible(False)
    fig.supxlabel("网络预测布雷概率")
    fig.supylabel("MC 布雷概率")
    fig.suptitle("独立测试集 · 下一格条件布雷概率校准")
    fig.tight_layout()
    fig.savefig(out/"test-q-calibration.png",dpi=160)
    plt.close(fig)
    fig, axes = plt.subplots(2,2,figsize=(10,6.5),sharex=True)
    for j,name in enumerate(("full","through-195")):
        hist = json.loads((out/f"{name}-history.json").read_text(encoding="utf-8"))
        for i,field in enumerate(("tail","q")):
            ax = axes[i,j]
            for split,c in (("train","#14769e"),("val","#bd5529")):
                ax.plot([h["epoch"] for h in hist],[h[f"{split}_{field}"] for h in hist],label=split,color=c)
            ax.set_title(f"{name} / {field}")
            ax.legend()
            ax.grid(alpha=.25)
    fig.supxlabel("Epoch")
    fig.tight_layout()
    fig.savefig(out/"learning-curves.png",dpi=160)
    plt.close(fig)


def evaluate(data, split, args):
    mothers = mother_scores(data,args.out)
    split_stats = {name:describe_split(data,indices,mothers) for name,indices in split.items()}
    write_json(args.out/"split-stats.json",split_stats)
    x,g = cache_features(data)
    hits,mine = (labels.sum(axis=1) for labels in label_counts(data,TEST_THRESHOLDS))
    counts = data["draws"].sum((1,2))
    idx = np.arange(len(data))
    natural = data["natural"][idx, data["order"][idx,data["prefix"]]]
    grouped = subgroup_ranges(data,mothers)
    results = {}
    for name in ("full","through-195"):
        net, metadata = checkpoint(args.out/f"{name}.pt",args.device)
        p,u = predict(net,x,g,TEST_THRESHOLDS,args.device)
        def subset(rows):
            return threshold_metrics(p[rows],u[rows],hits[rows],mine[rows],counts[rows],data["mode"][rows],natural[rows])
        metrics = {group:subset(inds) for group,inds in split.items()}
        test = split["test"]
        blocks = {name:{tag:subset(test[mask[test]]) for tag,mask in parts if mask[test].any()}
                  for name,parts in grouped.items()}
        results[name] = dict(checkpoint=metadata, parameters=sum(x.numel() for x in net.parameters()),
                             metrics=metrics, subgroups=blocks)
        print(f"{name} checkpoint={metadata['epoch']} params={results[name]['parameters']}",flush=True)
        for row in metrics["test"][::2]:
            print(f"  >{row['threshold']} hits={row['hits']} roots={row['hit_roots']} "
                  f"tail_ratio={row['tail']['ratio']} q_mae={row['q']['mae']}",flush=True)
    write_json(args.out/"prediction-metrics.json",results)
    plot_predict(args.out,results)




LAYOUT_DTYPE = np.dtype([("mines","u1",32),("dom","u1"),("bv","u1")])
GEN_TARGETS = np.array([160,180,190,200,210])
NATURAL_MIX = 0.03


class NativeClients:
    def __init__(self, executable, workers):
        self.executable = executable
        self.worker_count = workers
        self.workers = ThreadPoolExecutor(workers)
        self.local = threading.local()
        self.clients = []

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.workers.shutdown()
        for client in self.clients:
            client.stdin.close()
            if client.wait(timeout=10):
                raise RuntimeError("原生生成测试进程失败")

    def handle(self):
        if not hasattr(self.local,"client"):
            client = subprocess.Popen([self.executable,"generation-test"],stdin=subprocess.PIPE,stdout=subprocess.PIPE)
            self.clients.append(client)
            self.local.client = client
        return self.local.client

    def request(self, action, cell, cells, data=b""):
        p = self.handle()
        p.stdin.write(struct.pack("<II",action,cell)+cells+data)
        p.stdin.flush()
        return p.stdout

    def describe(self, key):
        cells, cell = key
        return struct.unpack("<ddd256f",self.request(0,cell,cells).read(1048))

    def enumerate(self, cells):
        stream = self.request(1,0,cells)
        count, = struct.unpack("<I",stream.read(4))
        return np.frombuffer(stream.read(32*count),dtype="V32").copy()

    def score(self, layouts):
        scores = []
        for i in range(0,len(layouts),512):
            block = layouts[i:i+512]
            output = self.request(2,len(block),bytes(256),block.tobytes()).read(2*len(block))
            scores.append(np.frombuffer(output,np.uint8).reshape(-1,2))
        return np.concatenate(scores)


def generation_roots(data, indices, count):
    # 只按可见特征分层，先照顾 k=0，再覆盖短前缀和较长前缀。
    k = data["prefix"][indices]
    reveal = (data["cells"][indices]<=8).sum(axis=1)
    sizes = [count//3, count//3, count-2*(count//3)]
    chosen = []
    for mask,take in zip((k==0,(k>0)&(k<32),k>=32),sizes):
        pool = indices[mask][np.argsort(reveal[mask],kind="stable")]
        ranks = np.floor(np.linspace(0,len(pool),take,endpoint=False)+len(pool)/(2*take)).astype(int)
        chosen.extend(pool[ranks].tolist())
    return chosen


def read_references(args, roots):
    args.replays.mkdir(parents=True,exist_ok=True)
    def load(i):
        destination = args.replays / f"root-{i:08d}.ref"
        if not destination.exists():
            subprocess.run([args.native,"train-reference","--roots",args.dataset/"roots.bin",
                            "--out-dir",args.dataset/"corpus","--root-index",str(i),"--layouts",destination],
                           check=True,timeout=60)
        return i,np.fromfile(destination,dtype=LAYOUT_DTYPE)
    with ThreadPoolExecutor(args.workers) as tasks:
        return dict(tasks.map(load,roots))


class Generation:
    def __init__(self, native, references):
        self.native = native
        key = np.concatenate([r["mines"] for r in references.values()]).view("V32").reshape(-1)
        exact = np.concatenate([np.column_stack((r["dom"],r["bv"])) for r in references.values()])
        self.existing, loc = np.unique(key,return_index=True)
        self.existing_labels = exact[loc]
        self.generated = {}
        self.reused = 0

    def endpoints(self, states):
        enumerated = dict(zip(states,self.native.workers.map(self.native.enumerate,states)))
        keys = np.unique(np.concatenate(list(enumerated.values())))
        pos = np.minimum(np.searchsorted(self.existing,keys),len(self.existing)-1)
        prev = self.existing[pos] == keys
        labels = np.empty((len(keys),2),dtype=np.uint8)
        labels[prev] = self.existing_labels[pos[prev]]
        self.reused += int(prev.sum())
        unseen, ids = [], []
        for i in np.flatnonzero(~prev):
            key = bytes(keys[i])
            if key in self.generated:
                labels[i] = self.generated[key]
            else:
                unseen.append(key)
                ids.append(i)
        if unseen:
            new = np.asarray(unseen,dtype="V32")
            batches = np.array_split(new,min(len(new),self.native.worker_count*3))
            new_labels = np.concatenate(list(self.native.workers.map(self.native.score,batches)),axis=0)
            labels[ids] = new_labels
            self.generated.update((key,(int(pair[0]),int(pair[1]))) for key,pair in zip(unseen,new_labels))
        return {state:(maps,labels[np.searchsorted(keys,maps)]) for state,maps in enumerated.items()}


def target_mask(scores,z):
    return 100*scores[:,1].astype(np.int32) > z*scores[:,0].astype(np.int32)


def finish_trajectory(trace, choices, scores, rng):
    eligible = np.flatnonzero(target_mask(scores,trace["target"]))
    terminal_count = len(choices)
    qualified = len(eligible)
    if qualified and rng.random() >= NATURAL_MIX:
        selected = rng.choice(eligible)
    else:
        selected = rng.integers(terminal_count)
    pair = scores[selected]
    hit = int(100*int(pair[1]) > trace["target"]*int(pair[0]))
    q_end = ((1-NATURAL_MIX)*hit/qualified if qualified else 0) + (NATURAL_MIX if qualified else 1)/terminal_count
    trace.update(dom=int(pair[0]),bv=int(pair[1]),hit=bool(hit),mines=bytes(choices[selected]).hex(),
                 terminal_count=terminal_count,terminal_qualified=qualified,q_end=q_end)
    trace["log_q"] += math.log(q_end)
    trace["log_w"] = -math.log(trace["initial_ways"]) - trace["log_q"]


def log_ess(log_weights):
    if not len(log_weights):
        return 0.
    v = np.asarray(log_weights)
    return float(np.exp(2*np.logaddexp.reduce(v)-np.logaddexp.reduce(2*v)))


def summarize_generation(data, roots, reference, traces):
    rows, errors = [], []
    for i in roots:
        original = reference[i]
        raw_ref = np.column_stack((original["dom"],original["bv"]))
        original_mines = np.unpackbits(original["mines"],axis=1,bitorder="little")
        unknown = data[i]["cells"]==9
        flags = data[i]["natural"]
        ambiguous = unknown & (flags>0) & (flags<1)
        for goal in GEN_TARGETS:
            selected = [r for r in traces if r["root"]==i and r["target"]==goal]
            good = [r for r in selected if r["hit"]]
            hit_ref = target_mask(raw_ref,goal)
            observed = original_mines[hit_ref]
            score = [100*r["bv"]/r["dom"] for r in selected]
            reference_score = 100*original["bv"].astype(float)/original["dom"]
            marker = np.array([r["hit"] for r in selected])
            log_w = np.array([r["log_w"] for r in selected])
            conditional_mae, unconditional_mae = None,None
            cells = ambiguous if ambiguous.any() else unknown
            if len(observed) and cells.any():
                q_ref = observed[:,cells].mean(axis=0)
                def marginal(histories):
                    payload = b"".join(bytes.fromhex(r["mines"]) for r in histories)
                    full = np.unpackbits(np.frombuffer(payload,dtype=np.uint8).reshape(-1,32),
                                         axis=1,bitorder="little")
                    return float(abs(full[:,cells].mean(axis=0)-q_ref).mean())
                unconditional_mae = marginal(selected)
                if good:
                    conditional_mae = marginal(good)
            for trace in selected:
                ref_at_parent = observed
                log_actual = 0.
                for depth, step in enumerate(trace["steps"]):
                    cell, mine, raw, used, native = step
                    if len(ref_at_parent)>=20:
                        truth = float(ref_at_parent[:,cell].mean())
                        errors.append((int(goal),depth,len(ref_at_parent),raw-truth,used-truth,native-truth))
                    ref_at_parent = ref_at_parent[ref_at_parent[:,cell]==mine]
                    log_actual += math.log(used if mine else 1-used)
                    if depth+1 in (1,4,8,16,32,64) and len(ref_at_parent)>=20:
                        trace.setdefault("reference_path_error",[]).append(
                            (depth+1,log_actual-math.log(len(ref_at_parent)/len(observed))))
            rows.append(dict(root=i,target=int(goal),n=len(selected),prefix=int(data[i]["prefix"]),
                             draws=len(original),mc_hits=int(hit_ref.sum()),generated_hits=len(good),
                             reference_mean=float(reference_score.mean()),
                             reference_target_mean=float(reference_score[hit_ref].mean()) if hit_ref.any() else None,
                             generated_target_mean=float(np.mean([100*r["bv"]/r["dom"] for r in good])) if good else None,
                             generated_mean=float(np.mean(score)),generated_sd=float(np.std(score)),
                             true_hist_5pp=np.histogram(reference_score,bins=np.arange(100,276,5))[0].tolist(),
                             true_target_hist_5pp=np.histogram(reference_score[hit_ref],bins=np.arange(100,276,5))[0].tolist(),
                             generated_hist_5pp=np.histogram(score,bins=np.arange(100,276,5))[0].tolist(),
                             conditional_marginal_mae=conditional_mae, proposal_marginal_mae=unconditional_mae,
                             ess=log_ess(log_w),event_ess=log_ess(log_w[marker]),
                             logw_percentiles=np.quantile(log_w,[0,.5,.9,.99,1]).tolist(),
                             is_tail=float(np.exp(np.logaddexp.reduce(log_w[marker])-math.log(len(selected)))) if marker.any() else 0.,
                             no_qualifying_end=sum(r["terminal_qualified"]==0 for r in selected),
                             mean_steps=float(np.mean([len(r["steps"]) for r in selected]))))
    depth_report = []
    e = np.array(errors).reshape(-1,6)
    for target in GEN_TARGETS:
        for lo,hi in [(0,1),(1,4),(4,8),(8,16),(16,32),(32,64),(64,256)]:
            rows_ = e[(e[:,0]==target)&(e[:,1]>=lo)&(e[:,1]<hi)]
            if len(rows_):
                depth_report.append(dict(target=int(target),start=lo,end=hi,comparisons=len(rows_),
                                         mean_ref_hits=float(rows_[:,2].mean()),bias=float(rows_[:,3].mean()),
                                         raw_mae=float(abs(rows_[:,3]).mean()),used_mae=float(abs(rows_[:,4]).mean()),
                                         native_mae=float(abs(rows_[:,5]).mean())))
    return rows,depth_report


def generation_test(data, split, args):
    if args.native is None or args.replays is None:
        raise ValueError("生成评估需要 --native 和 --replays")
    start = time.monotonic()
    roots = generation_roots(data,split["test"],args.generation_roots)
    write_json(args.out/"generation-roots.json",roots)
    references = read_references(args,roots)
    net,_ = checkpoint(args.out/"full.pt",args.device)
    rng = np.random.default_rng(args.seed+17)
    traces = [dict(root=i,target=int(target),log_q=0.,steps=[],initial_ways=float(data[i]["ways"]))
              for i in roots for target in GEN_TARGETS for _ in range(args.generation_draws)]
    board = np.stack([data[r["root"]]["cells"] for r in traces])
    order = np.stack([data[r["root"]]["order"] for r in traces])
    order_count = np.array([data[r["root"]]["order_count"] for r in traces])
    prefix = np.array([data[r["root"]]["prefix"] for r in traces],dtype=np.int64)
    flags = np.unpackbits(np.stack([data[r["root"]]["flags"] for r in traces]),axis=1,bitorder="little")
    target_col = np.searchsorted(GEN_TARGETS,[r["target"] for r in traces])
    active = np.arange(len(traces))
    completed = 0
    with NativeClients(args.native,args.workers) as native:
        generation = Generation(native,references)
        while len(active):
            cells = order[active,np.minimum(prefix[active],255)]
            keys = [(board[i].tobytes(),int(cell)) for i,cell in zip(active,cells)]
            unique = list(dict.fromkeys(keys))
            snapshot = dict(zip(unique,native.workers.map(native.describe,unique)))
            reached = np.array([snapshot[key][0]<8192 for key in keys])
            if reached.any():
                ends = list(dict.fromkeys(key[0] for key,done in zip(keys,reached) if done))
                endings = generation.endpoints(ends)
                for i,key,done in zip(active,keys,reached):
                    if done:
                        finish_trajectory(traces[i],*endings[key[0]],rng)
                completed += int(reached.sum())
            active = active[~reached]
            if not len(active):
                break
            for_step = np.asarray([snapshot[key] for key,done in zip(keys,reached) if not done])
            cells = cells[~reached]
            p = for_step[:,1:3]
            ways = for_step[:,0]
            native_mine = p[:,0]/p.sum(axis=1)
            both = (p>0).all(axis=1)
            raw = native_mine.copy()
            if both.any():
                bx, bg = features(board[active[both]],flags[active[both]],for_step[both,3:].astype(np.float32),
                                  cells[both],prefix[active[both]],order_count[active[both]],ways[both])
                _, v = predict(net,bx,bg,GEN_TARGETS,args.device)
                raw[both] = v[np.arange(len(v)),target_col[active[both]]]
            used = (1-NATURAL_MIX)*raw + NATURAL_MIX*native_mine
            used[both] = np.clip(used[both],1e-12,1-1e-12)
            mine = rng.random(len(active)) < used
            realized = np.where(mine,used,1-used)
            board[active,cells] = np.where(mine,10,11)
            prefix[active] += 1
            for i,c,m,q,u,p0,qi in zip(active,cells,mine,raw,used,native_mine,realized):
                traces[i]["log_q"] += math.log(qi)
                traces[i]["steps"].append((int(c),int(m),float(q),float(u),float(p0)))
            if completed and (max(len(traces[i]["steps"]) for i in active)%16==0):
                print(f"generation completed={completed}/{len(traces)} elapsed={time.monotonic()-start:.1f}s",flush=True)
        reuse_count, novel_count = generation.reused,len(generation.generated)
    rows,depth = summarize_generation(data,roots,references,traces)
    with (args.out/"generation-traces.jsonl").open("w",encoding="utf-8") as f:
        for trace in traces:
            f.write(json.dumps(trace,ensure_ascii=False)+"\n")
    summary = dict(roots=roots,draws_per_target=args.generation_draws,natural_mix=NATURAL_MIX,
                   scores_reused=reuse_count,new_layouts_scored=novel_count,elapsed=time.monotonic()-start,
                   roots_by_target=rows,depth_error=depth)
    write_json(args.out/"generation-metrics.json",summary)
    print(f"generation complete {len(traces)} layouts; new terminal candidates {novel_count}; "
          f"reused labels {reuse_count}; seconds={summary['elapsed']:.1f}",flush=True)



def arguments():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=("train", "evaluate", "generate-test"))
    parser.add_argument("--cache", type=Path, required=True)
    parser.add_argument("--dataset", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--device", default="cuda")
    parser.add_argument("--seed", type=int, default=20261210)
    parser.add_argument("--width", type=int, default=32)
    parser.add_argument("--blocks", type=int, default=3)
    parser.add_argument("--epochs", type=int, default=28)
    parser.add_argument("--batch", type=int, default=128)
    parser.add_argument("--lr", type=float, default=0.0015)
    parser.add_argument("--max-supervised", type=int, choices=(195,220), default=220)
    parser.add_argument("--native", type=Path)
    parser.add_argument("--replays", type=Path)
    parser.add_argument("--generation-roots", type=int, default=12)
    parser.add_argument("--generation-draws", type=int, default=24)
    parser.add_argument("--workers", type=int, default=10)
    args = parser.parse_args()
    if args.generation_roots < 3 or args.generation_draws < 1 or args.workers < 1:
        parser.error("生成评估至少选择三个根，每个目标至少生成一次，worker 数必须为正")
    return args


def main():
    args = arguments()
    args.out.mkdir(parents=True, exist_ok=True)
    data = read_data(args.cache)
    split = split_roots(args.dataset, data, args.out, args.seed)
    if args.action == "train":
        train(data,split,args)
    elif args.action == "evaluate":
        evaluate(data, split, args)
    else:
        generation_test(data, split, args)


if __name__ == "__main__":
    main()

