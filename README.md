# mss-engine

[English](README.md) | [简体中文](README_zh.md)

`mss-engine` is a high-performance, C-style C++20 Minesweeper computational library and interactive application for exact probability calculation, win-rate solving, efficiency (ThrP / DOM) analysis, replay review, and high-efficiency board research. Within its scope, it strictly dominates other Minesweeper solvers on the speed–strength Pareto frontier.

- **Live Web App (recommended, zero setup)**: [https://sigmasagittari.github.io/mss-engine/](https://sigmasagittari.github.io/mss-engine/)
- Supports English, Simplified Chinese (汉语), and Vietnamese (Tiếng Việt), with interactive play, board editing, position analysis, Minesweeper Online (WoM) replay import & move grading (`Great`–`Blunder` + isolated-island ZiNi loss), efficiency board generation, and ZNT distribution exploration.

---

## Strength vs. Top Human Play

| Domain | Relative to Top Humans |
| --- | --- |
| Winrate (any board) | Far above top human level |
| Beginner Efficiency | Far above top human level |
| Intermediate Efficiency | Slightly below top human level |
| Intermediate Safe Efficiency | Slightly below top human level |
| Expert Efficiency | Slightly below top human level |
| Expert Safe Efficiency | Slightly above top human level |
| Custom Efficiency | Depends on board |

---

## Core Engines

### 1. Exact Probability Engine (Foundation)

- Full-board exact mine probability evaluation with naive minimum-probability greedy play runs at tens of thousands of games per second.
- `ShapeSolver` partitions the unknown frontier into connected components and groups identically constrained cells into boxes, using depth-first search (`dfs_solver`) below 35 boxes and variable elimination (`graph_solver`) for larger components.
- `graph_solver` maintains a dynamic greedy elimination order (also comparing row and column scan orders at 60+ boxes), merges equivalent frontier states, and computes exact box probabilities in a backward pass.
- Provides exact per-outcome `Observe` probability distributions and incremental position updates for upper-level engines.

### 2. Winrate Engine

- Reaches a **41.35%** Expert (`30×16`, 99 mines) win rate at a 100k-node `AnytimeSearch` budget (95% confidence lower bound about 41.3%, benchmarked across millions of games).
- Relative to the estimated ~42% theoretical ceiling for Expert, [JSMinesweeper](https://davidnhill.github.io/JSMinesweeper/index.html) (most optimistic estimate ~41.1%–41.15%) leaves a 0.85%–0.90% gap; `mss-engine` narrows it to 0.65% — cutting avoidable losses by roughly 24%–28%. The lead widens further with larger budgets, bigger boards, or higher mine densities.
- Combines a built-in catalog of 533 50-50 patterns (`LongTermRisk` Forced/Semi-50-50 diagnostics) with exact endgame `BruteForce` takeover.
- Search throughput is roughly **100k nodes/s** in the browser (WebAssembly SIMD) and **400k nodes/s** in native local deployment.

### 3. Efficiency engines

[ZiNi](code/algo/zini_engine) computes click counts and generates boards from known layouts. [ThrP](code/algo/thrp_engine) chooses moves with incomplete information and uses ZiNi to evaluate possible layouts.

- **Exact DOM (minimum clicks)**: Built on the dynamic programming algorithm from [clmpk/min-clicks](https://github.com/clmpk/min-clicks) with single-board optimizations, plus `JointFilter` (batch DOM via a shared active-frontier decision diagram) delivering a tens-of-times speedup on ~1M compatible layouts sharing a parent board.
- **MoveProof**: Directly proves globally optimal single opens, chords, and isolated-island plays without search.
- **Neural network midgame ([`anchor v2`](docs/report/thrp-model-evolution.md))**: On standard Intermediate boards, a `W32` helper automatically tunes the `W96` conditional policy network, scoring **925.32 EXP** on 300,000 high-potential (`>160%`) boards and **9.592 EXP** zero-shot on 100,000 natural Expert boards (**128.07%** winning mean efficiency). Both builds share [network.bin](code/ui/web/network.bin) (3,019,580 bytes). `JavaSafeEff` is also available on all board sizes.

---

## High-Efficiency Board Generation & ZNT Distribution

### Efficiency Board Generator (`EffBoardGen` & `Astras_zini`)

- Screens uniformly random natural boards across Beginner, Intermediate, Expert, and custom dimensions using **approximate pre-screening + legal upper-bound fast-accept + exact DOM verification** (`< 1%` miss rate; every accepted board is strictly guaranteed to meet the target efficiency).
- On CPU, combines per-difficulty bitmap pre-screening, **`Astras_zini`** tight legal click upper bounds, and unified single/multi-threaded streaming search. For ultra-high Intermediate thresholds, `Astras_zini` and bitmap `Dom` also serve as the high-speed CPU verification backend behind an external CUDA GPU pre-screening pipeline (cascaded device pools + lightweight CNN).

Expected Intermediate (`16×16`, 40 mines) generation throughput on Ryzen 7 9850X3D + RTX 5080 (code calibrates 13 gates from `160%` to `220%` in 5% steps; selected gates shown below; `< 1%` miss-rate pre-screening with legal upper-bound fast-accept and exact DOM verification for borderline boards; computed as steady-state natural-board scan throughput × `znt_data.js` target frequency to avoid rare-hit Poisson variance):

| Intermediate Gate | CPU 1T | CPU 8T | GPU Pre-Screen + CPU 8T | GPU Equiv. Scan Rate |
| --- | ---: | ---: | ---: | ---: |
| `160%` | 5,161 boards/s | 33,780 boards/s | **75,605 boards/s** | 0.77M boards/s |
| `180%` | 1,112 boards/s | 7,252 boards/s | **20,118 boards/s** | 4.80M boards/s |
| `190%` | 366.4 boards/s | 2,316 boards/s | **9,717 boards/s** | 20.6M boards/s |
| `200%` | 100.5 boards/s | 616.5 boards/s | **4,457 boards/s** | 100M boards/s |
| `210%` | 12.3 boards/s | 72.9 boards/s | **1,678 boards/s** | 1.02B boards/s |
| `220%` | 0.59 boards/s | 3.47 boards/s | **507.1 boards/s** | 10.5B boards/s |

### ZNT Distribution & Rare-Tail Statistics

Viewable in the built-in interactive frequency table and zoomable log-scale heatmap:

- **Beginner (`9×9`, 10 mines)**: **exact full enumeration** of all `1,878,392,407,320` (1.878T) boards;
- **Intermediate (`16×16`, 40 mines)**: 896M natural boards (exact DOM) + 82,252 unbiased multi-level splitting trees extending into the extreme tail;
- **Expert (`16×30`, 99 mines)**: 99.2M natural boards (exact DOM; splitting not yet performed).

Intermediate rare-tail probability estimates (`ZNT ≥ 250%` is purely of academic interest and practically never encountered in real play):

| Intermediate Gate | Probability | Odds (1 in N) | Relative SE (RSE) |
| --- | ---: | ---: | ---: |
| `ZNT ≥ 220%` | `4.829 × 10⁻⁸` | `2.07 × 10⁷` (20.71M) | `3.01%` |
| `ZNT ≥ 250%` | `4.933 × 10⁻¹⁴` | `2.03 × 10¹³` | `6.98%` |
| `ZNT ≥ 260%` | `2.264 × 10⁻¹⁶` | `4.42 × 10¹⁵` | `14.59%` |
| `ZNT ≥ 270%` | `1.042 × 10⁻¹⁸` | `9.60 × 10¹⁷` | `61.57%` |

---

## Web App vs. Local Native Deployment

| Mode | Best For | Key Differences |
| --- | --- | --- |
| **Live Web App** | Everyday play, analysis, replay review, and normal board generation | Zero install; runs single-threaded in the browser via WebAssembly (~100k nodes/s Anytime search) |
| **Local Native Build (Windows)** | Heavy compute (large boards, high-ZNT board generation, deep endgame bruteforce) | Same browser UI backed by a local native C++20 HTTP server: enables **multi-threaded endgame bruteforce and board generation**, ~400k nodes/s Anytime search (~4× faster) |

### Building Locally on Windows

- **MinGW-w64 (C++20)**: Run `build.bat` to compile and launch the local server in your browser (`build.bat --build-only` compiles `build-mingw/mss018.exe` without launching; run from the repo root so it loads `code/ui/web/` and the shared model). Update the MinGW path at the top of `build.bat` if it is not installed under `D:/codeenvset/mingw64/bin/`.
- **Visual Studio**: Open `vs/mss.sln` directly (run `sync_vs.bat` after adding or removing source files).

---

## Documentation & Research Tools

Active source lives under `code/` (`core/` containers, `game/` board state, `algo/` the three solver engines, `ui/` native server & web UI, and `tools/` offline toolchains). Detailed conventions, model reports, and tool build instructions live in their own docs:

- [Documentation Index](docs/README.md)
- [ThrP Neural Network Model Evolution (`tau v1` → `anchor v2`)](docs/report/thrp-model-evolution.md)
- Utilities: [export_cpp.py](code/tools/export_cpp.py) (exports `code/ui/web/network.bin`) and `code/tools/fifty_fifty_catalog/` (50-50 pattern catalog generator)

---

## Acknowledgements

- [davidnhill / JSMinesweeper](https://davidnhill.github.io/JSMinesweeper/index.html) — foundational inspiration for almost every part of this project.
- [clmpk / min-clicks](https://github.com/clmpk/min-clicks) — insightful dynamic programming algorithm for exact minimum clicks (DOM), completing the final piece of the ZiNi-ThrP solver.

---

## License

This project is licensed under the [MIT License](LICENSE).
