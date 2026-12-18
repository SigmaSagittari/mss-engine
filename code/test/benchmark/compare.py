"""python compare.py OLD NEW [--scale 10]  （源码目录或已插桩的 checkup 可执行文件）"""
import argparse
import concurrent.futures
import math
import statistics
import subprocess
import sys
import tempfile
from collections import defaultdict
from pathlib import Path

ENTRY = Path(__file__).with_name("checkup.cpp").resolve()
FLAGS = "-std=c++20 -O2 -Wall -Wextra -pedantic -Werror -pthread".split()


def build(source, work):
    if source.is_file():
        return source.resolve()
    code = (source / "code" if (source / "code").exists() else source).resolve()
    folder = code / "algo/thrp_engine/bruteforce"
    old = (folder / "strategy.cpp").exists()
    flags = FLAGS + ["-I", str(code)] + (["-DMSS_017"] if old else [])
    target = folder / ("strategy.cpp" if old else "bruteforce.cpp")
    body = target.read_text(encoding="utf8")

    def after(key, addition):
        nonlocal body
        if body.count(key) != 1:
            raise ValueError(f"{target} 计时位置失配 {key}")
        body = body.replace(key, key + addition)

    # 只给临时副本插入计数，避免改变引擎接口和正式目标文件。
    if old:
        after("config.filter, filtered, notifyFilter);", " counters.root = counters.joint = counters.elapsed(counters.start);")
        body = body.replace("planner.estimate(geometry,", "auto pricing = Clock::now(); planner.estimate(geometry,")
        after("planPool, remaining, result);\n        estimateCache.store(key, remaining, result);",
              " counters.pricing += counters.elapsed(pricing); ++counters.scans;")
        after("Answer search(Batch &batch, const Node &node) {", " ++counters.nodes;")
        after("if (plan.coverage == Coverage::Untried) {", " counters.plan = Clock::now();")
        after(" - spent, planPool);", """
                counters.tables += counters.elapsed(counters.plan);
                ++counters.builds;
                counters.complete += plan.coverage == Coverage::Complete;
                counters.optimum += plan.coverage == Coverage::RootOptimum;""")
        after("else if (regions.size < 2) ", "++counters.dom, ")
        after("const int value = ThrPDom().minimum(geometry.board, board.mines, isolated);", " ++counters.dom;")
    else:
        after("JointFilter::Result &filtered = getWorkspace().filtered;", " Clock::time_point filterStart = Clock::now();")
        fallback = "        if (!check.running()) return false;"
        end = "    if (!filtered.layouts.size)" if "if (!filtered.layouts.size)" in body else "    for (int i = 0; i < filtered.layouts.size; ++i)"
        after(fallback, "")
        after("    }\n" + end, "")
        timer = "counters.joint = counters.elapsed(filterStart);\n"
        body = body.replace(fallback, "        " + timer + fallback)
        body = body.replace(end, "    " + timer + end)
        if "Dom().first(" in body:
            after("Dom().first(s.state, certain, entry.minimum);", " ++counters.dom;")
        else:
            after("Dom().plan(s.state, frontier.hidden, certain, sequence);", " ++counters.dom;")
        body = body.replace("PlanTable().estimate(s.topology,", "auto pricing = Clock::now(); PlanTable().estimate(s.topology,")
        after("table, s.plans, target.data + quote.offset);",
              " counters.pricing += counters.elapsed(pricing); ++counters.scans;")
        after("bool root = s.stack.size == 0;", " ++counters.nodes;")
        after("void BruteForce::buildPlans(Pool::Search &s, int id) {", " counters.plan = Clock::now();")
        after("budget - s.rootPaid, s.plans);", """
    counters.tables += counters.elapsed(counters.plan);
    ++counters.builds;
    counters.complete += s.tables[layout.rank].coverage == PlanTable::Result::Coverage::Complete;
    counters.optimum += s.tables[layout.rank].coverage == PlanTable::Result::Coverage::RootOptimum;""")
        after("minimum = Dom().minimum(mines, s.state, budget);", " ++counters.dom;")
    work.mkdir(exist_ok=True)
    copy = work / target.name
    copy.write_text(body, encoding="utf8")
    files = [p for part in ("core", "game", "algo") for p in sorted((code / part).rglob("*.cpp"))]
    review = code / "ui/internal/review.cpp"
    if review.exists():
        files.append(review)
    files.append(ENTRY)

    def compile_unit(path):
        obj = work / ("checkup.o" if path == ENTRY else "_".join(path.relative_to(code).parts) + ".o")
        args = ["-DMSS_COUNTERS", "-include", ENTRY, copy] if path == target else [path]
        subprocess.run(["g++", *flags, "-c", *args, "-o", obj], check=True, timeout=180)
        return obj

    with concurrent.futures.ThreadPoolExecutor(6) as pool:
        objects = list(pool.map(compile_unit, files))
    exe = work / "checkup"
    subprocess.run(["g++", "-pthread", *objects, "-o", exe], check=True, timeout=60)
    return exe


def summary(values, speed=False):
    if not values:
        return "—"
    ordered = sorted(values)
    return "/".join(f"{n:.3f}" for n in (statistics.median(ordered), ordered[math.ceil(.9 * len(ordered)) - 1],
                                          ordered[0 if speed else -1]))


def report(results, out, scale=1):
    old, new = results
    groups = defaultdict(list)
    worst, regressions, mismatches = [], [], []
    for key in sorted(old.keys() | new.keys()):
        name, board = key
        a, b = old.get(key), new.get(key)
        if name == "Timeout":
            mismatches.append((name, board, a, b))
            continue
        if name == "Search" and not (a and b and a[1] and b[1]):
            if bool(a and a[1]) != bool(b and b[1]):
                mismatches.append((name, board, a, b))
            continue
        if name == "JavaSafeEff" and a and b and not (a[1] and b[1]):
            if a[1] != b[1]:
                mismatches.append((name, board, a[2:], b[2:]))
            # 0.17 无必安时直接返回，单列后备耗时，保留原始记录供核查。
            if b[3]:
                groups["JavaSafeEff回退"].append((board, None, (b[0], int(b[2] >= 0), *b[2:])))
            else:
                groups["JavaSafeEff未配对"].append((board, a, b))
            continue
        if a is None or b is None:
            if not (a is None and (name == "Review" or name == "Network" and not board.startswith("Int"))):
                raise ValueError(f"漏测 {key}")
        elif a[2] != b[2] or name == "ThrP" and a[4] != b[4] or name == "PlanTable" and a[3:] != b[3:]:
            mismatches.append((name, board, a[2:], b[2:]))
        groups[name].append((board, a, b))
        if name in ("1T", "4T", "16MiB", "256MiB", "1MiB") and b[4] < 4096:
            groups[name + "<4096"].append((board, a, b))
        if name == "PlanTable" and a[1] and b[1] and ("Timeout", board) not in new:
            groups["双方建表且未超时"].append((board, a, b))
    rows = []
    for name, entries in groups.items():
        sides = [[v[i] for v in entries if v[i] is not None] for i in (1, 2)]
        rates = [f"{len(s)}·{sum(v[1] for v in s)/len(s):.1%}" if s else "—" for s in sides]
        times = [summary([v[0]/1000 for v in s]) for s in sides]
        paired = [(a[0]/b[0], name, board, a[0]/1000, b[0]/1000)
                  for board, a, b in entries if a and b and min(a[0], b[0]) > 0 and name != "JavaSafeEff未配对"]
        speeds = [v[0] for v in paired]
        # 均值比较固定在相同盘面，保留建表或估价未发生的零耗时。逐手比值只取非零对。
        matched = [(a[0], b[0]) for _, a, b in entries if a and b and name != "JavaSafeEff未配对"]
        means = [statistics.fmean(column) / 1000 for column in zip(*matched)] if matched else [
            statistics.fmean(v[0] for v in side) / 1000 if side else None for side in sides]
        ratio = means[0] / means[1] if matched and means[1] else None
        middle = statistics.median(speeds) if speeds else None
        if (ratio is not None and ratio < 1) or (middle is not None and middle < 1):
            regressions.append((name, ratio, middle))
        # 原始模块才入榜。同一盘的派生分组不重复排名，超时另报。
        worst.extend(row for row in paired if (name, row[2]) in old and (name, row[2]) in new
                     and old[name, row[2]][1] and new[name, row[2]][1] and row[0] < 1
                     and ("Timeout", row[2]) not in old and ("Timeout", row[2]) not in new)
        origin = "PlanTable" if name == "双方建表且未超时" else name.split("<")[0]
        boards = {board for board, _, _ in entries}
        rows.append([name, *rates, str(len(matched)), *(f"{v:.3f}" if v is not None else "—" for v in means),
                     f"{ratio:.4f}" if ratio is not None else "—", *times, str(len(speeds)), summary(speeds, True),
                     str(sum(x < 1 for x in speeds)), str(sum(m[0] == origin and m[1] in boards for m in mismatches))])
    (out / "regressions.tsv").write_text("ratio\tmodule\tboard\told_us\tnew_us\n" + "".join(
        "\t".join(map(str, row)) + "\n" for row in sorted(worst) if row[0] < 1))
    print("|退化项|均值加速比|中位加速比|\n|---|---:|---:|")
    for name, ratio, middle in sorted(regressions, key=lambda row: row[1] if row[1] is not None else math.inf):
        print("|" + name + "|" + "|".join(f"{v:.4f}×" if v is not None else "—" for v in (ratio, middle)) + "|")
    print("\n|最差加速比 Top-5（至少一侧 ≥10 μs）|盘面|旧 μs|新 μs|加速比|\n|---|---|---:|---:|---:|")
    for ratio, name, board, a, b in sorted(row for row in worst if max(row[3:]) >= 10)[:5]:
        print(f"|{name}|{board}|{a:.3f}|{b:.3f}|{ratio:.5g}×|")
    print("\n|增时 Top-5|盘面|旧 ms|新 ms|增加 ms|\n|---|---|---:|---:|---:|")
    for _, name, board, a, b in sorted(worst, key=lambda row: row[3] - row[4])[:5]:
        print(f"|{name}|{board}|{a/1000:.6f}|{b/1000:.6f}|{(b-a)/1000:.6f}|")
    print("\n|模块|旧 n·有效率|新 n·有效率|均值配对|旧均值 μs|新均值 μs|均值加速比|旧 μs 中/P90/最差|新 μs 中/P90/最差|非零配对|加速比 中/P90/最差|<1×|输出差异|")
    print("|---|" + "---:|" * 12)
    for row in rows:
        print("|" + "|".join(row) + "|")
    print("必猜中局", len({b.split('-')[0] for b, _, _ in groups["Anytime"]}), len(groups["Anytime"]))
    print(f"效率流 Beg 9×9/10 200%×{50*scale}、Int 16×16/40 180%×{40*scale}、Exp 16×30/99 160%×{30*scale}。胜率流各 {40*scale} 局。")
    print("均值加速比为配对总耗时之比。无配对时单列各自均值。分位数按各侧实际记录统计。")
    print("种子 (77+1000×难度,1)，效率连续取 nextSeed，胜率逐局加序号，局号从 0 开始。")
    print("0.17 限额栏使用无上限 4T。Network 比较候选与特征生成。计时为零的未建表项仍计样本。")
    for item in mismatches:
        if item[0] == "Timeout":
            print("超时", item)
    for name, entries in groups.items():
        for board, a, b in entries:
            if (name == "ThrP" and board.split("-")[0] in {"Beg17","Beg24","Beg32","Beg37","Beg48"}) or board in ("Beg0-1-2", "Exp34-124-1", "Exp34-126-1", "Exp34-171-1", "Int26-29-0"):
                print(name, board, a, b)
    return mismatches


def replay(exe, batch, path):
    try:
        return subprocess.check_output([exe], input="".join(batch), text=True, timeout=1860)
    except (subprocess.TimeoutExpired, subprocess.CalledProcessError) as error:
        if isinstance(error, subprocess.CalledProcessError) and error.returncode != 124:
            raise
        if not all(game.startswith("1 ") for game in batch):
            raise
        print(path, "胜率批次超时，逐局分轮重跑", file=sys.stderr, flush=True)
    rows = []
    for index, game in enumerate(batch):
        timings, outputs = defaultdict(list), {}
        for turn in range(1, 22):
            raw = subprocess.check_output([exe, "round", str(turn)], input=game, text=True, timeout=1860)
            if not raw:
                break
            path.with_suffix(f".{index}.{turn}.log").write_text(raw)
            for line in raw.splitlines():
                name, board, ns, *record = line.split()
                key = name, board
                if key in outputs and record[:2] != outputs[key][:2]:
                    raise ValueError("分轮输出差异 " + line)
                timings[key].append(float(ns))
                outputs[key] = record
        for key, values in timings.items():
            record = outputs[key]
            expected = 1 if key[0] == "Anytime" else 21 if int(record[-1]) < 4096 else 11
            if len(values) != expected:
                raise ValueError(f"{key} 采样次数错误")
            rows.append(" ".join((*key, f"{statistics.fmean(values):.3f}", *record)) + "\n")
    return "".join(rows)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("old", type=Path)
    parser.add_argument("new", type=Path)
    parser.add_argument("--out", type=Path, default=Path("checkup-results"))
    parser.add_argument("--scale", type=int, default=1, help="各难度对局数倍数，连续生成新种子，固定回归盘只计一次")
    args = parser.parse_args()
    if not 1 <= args.scale <= 2147483647 // 50:
        parser.error("无效倍数")
    args.out.mkdir(parents=True, exist_ok=False)
    with tempfile.TemporaryDirectory() as directory:
        exes = [build(p, Path(directory) / str(i)) for i, p in enumerate((args.old, args.new))]
        command = [exes[1], "generate"]
        if args.scale != 1:
            command.append(str(args.scale))
        games = subprocess.check_output(command, text=True, timeout=1860).splitlines(True)
        (args.out / "games.txt").write_text("".join(games))
        targets = [(s, d, i) for s in range(2) for d in range(3) for i in range((40 if s else 50-10*d) * args.scale)]
        if [tuple(map(int, g.split()[:3])) for g in games] != targets + [(2, 0, 0)]:
            raise ValueError("未完成指定对局")
        results = [{}, {}]
        for offset in range(0, len(games), 10):
            batch = games[offset:offset+10]
            for side in ((0, 1) if offset % 20 == 0 else (1, 0)):
                print(offset, side, file=sys.stderr, flush=True)
                path = args.out / f"{side}-{offset}.txt"
                raw = replay(exes[side], batch, path)
                path.write_text(raw)
                for line in raw.splitlines():
                    name, board, ns, *record = line.split()
                    if (name, board) in results[side]:
                        raise ValueError("重复盘面 " + line)
                    results[side][name, board] = (float(ns), *map(int, record))
                if not any(k == "Root" and v[0] for (k, _), v in results[side].items()):
                    raise ValueError("缺少分段计时，请直接传两个源码目录")
        diff = report(results, args.out, args.scale)
        (args.out / "diff.txt").write_text("".join(f"{v}\n" for v in diff))
        if diff:
            sys.exit(f"{len(diff)} 项输出差异，见 {args.out}/diff.txt")


if __name__ == "__main__":
    main()
