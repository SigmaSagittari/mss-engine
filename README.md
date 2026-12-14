# mss-engine

[English](README.md) | [简体中文](README_zh.md)

`mss-engine` (v0.17) is a high-performance, C-style C++20 Minesweeper computational library and web application for win-rate solving, efficiency (ThrP / DOM) analysis, replay review, and high-efficiency board research. Within its scope, it strictly dominates all other Minesweeper solvers on the performance–quality Pareto frontier.

Live Web App (WebAssembly): [https://sigmasagittari.github.io/mss-engine/](https://sigmasagittari.github.io/mss-engine/)  
Direct workspaces: [Efficiency](https://sigmasagittari.github.io/mss-engine/efficiency/) · [Winrate](https://sigmasagittari.github.io/mss-engine/winrate/)

---

## Highlights & Benchmarks

### Strength vs. Top Human Play

| Domain | Relative to Top Humans |
| --- | --- |
| Winrate (any board) | Far above top human level |
| Beginner Efficiency | Far above top human level |
| Intermediate Efficiency | Slightly below top human level |
| Expert Efficiency | Not yet implemented |

### Winrate Engine
- Reaches a 41.35% Expert (`30×16`, 99 mines) win rate at a 100k-node AnytimeSearch budget (95% confidence lower bound ~41.3%, benchmarked across millions of games).
- Relative to the ~42% estimated theoretical upper bound for Expert, [JSMinesweeper](https://davidnhill.github.io/JSMinesweeper/index.html) (most optimistic estimate ~41.1%–41.15%) leaves a 0.85%–0.90% gap to optimal play; `mss-engine` (41.35%) narrows this gap to 0.65% — cutting avoidable losses relative to the ~42% ceiling by roughly 24%–28% (and even more if the true ceiling lies below 42%).
- Win rate continues to scale with larger node budgets, and the gap widens further on higher-density or larger boards.
- Search throughput is roughly 100k nodes/s in the browser (WebAssembly SIMD) and 400k nodes/s in native local deployment.

### Exact Probability Engine
- Full-board exact mine probability evaluation with naive minimum-probability greedy play runs at tens of thousands of games per second.
- Uses a two-tier exact solver: connected frontier components and equivalence boxes are solved with lightweight DFS (`dfs_solver`) on typical positions and automatically fall back to a graph-theory frontier-cut / variable-elimination solver (`graph_solver`, supporting `Auto` and `AutoSA` ordering) on complex or hand-crafted boards — handling extreme artificial puzzles with strictly higher solvable complexity per unit time than existing solvers.

### Efficiency (ThrP) & Batch DOM Engine
- **Exact DOM (minimum clicks)**: Built on the DP algorithm from [clmpk/min-clicks](https://github.com/clmpk/min-clicks) with single-board optimizations, plus a Joint Filter (batch DOM) engine using a shared active-frontier decision diagram. On ~1M compatible layouts sharing the same parent board, batch DOM achieves a double-digit (tens of times) speedup.
- **MoveProof**: Proves globally optimal single opens, chords, and isolated-island plays directly without exhaustive search.
- **Neural Network Midgame**: The built-in midgame policy currently uses `v3-tau` (for Intermediate `16×16`, 40 mines), trained iteratively via Monte Carlo rollouts grounded in the Policy Improvement Theorem, and substantially outperforms davidnhill's `JavaSafeEff`. Training variance is the current bottleneck under active research for the next generation (offline iterations through v5 and variance-reduction experiments are documented in [`docs/report/`](docs/README.md)).

### ZNT Distribution & Rare Board Sampling
- Includes natural DOM frequency tables sampled from 17.2B Beginner, 896M Intermediate, and 99.2M Expert boards, combined with statistically unbiased multi-level splitting estimation (82,252 independent root trees) extending deep into the Intermediate high-ZNT tail:
  - `ZNT ≥ 220%`: `4.829 × 10⁻⁸` (~1 in 20.71M), SE `1.46 × 10⁻⁹` (RSE 3.01%)
  - `ZNT ≥ 250%`: `4.933 × 10⁻¹⁴` (~1 in `2.03 × 10¹³`), SE `3.44 × 10⁻¹⁵` (RSE 6.98%)
  - `ZNT ≥ 260%`: `2.264 × 10⁻¹⁶` (~1 in `4.42 × 10¹⁵`), SE `3.30 × 10⁻¹⁷` (RSE 14.59%)
  - `ZNT ≥ 270%`: `1.042 × 10⁻¹⁸` (~1 in `9.60 × 10¹⁷`), SE `6.41 × 10⁻¹⁹` (RSE 61.57%)
- Boards at `ZNT ≥ 250%` are purely of academic and statistical interest and are practically never encountered in real play.

---

## Web & Desktop Application

The UI supports English, Simplified Chinese (汉语), and Vietnamese (Tiếng Việt), and runs either as a local native Windows HTTP server (with multi-threaded endgame bruteforce) or fully client-side via WebAssembly in a Web Worker.

### Winrate Workspace
- **Play & Analysis**: Custom boards up to `100×100`, interactive cell editor, deterministic 128-bit hex seeds, and JSON / davidnhill board import & export.
- **Anytime Tree Search**: Progressive depth search with live node count, speed, depth history, configurable widths/budgets, and pause/resume controls.
- **Exact Endgame Bruteforce**: Automatic takeover below a configurable layout threshold (Normal and Multimask backends; multi-threaded natively).
- **Long-Term Risk (LTR) & Observe Diagnostics**: Built-in catalog of 533 50-50 patterns for Forced/Semi-50-50 detection and conditional risk breakdown, alongside exact per-outcome `Observe` probabilities and child scores.

### Efficiency Workspace
- **ThrP Solver**: Combines `MoveProof`, exact root filtering (`JointFilter`), and strategy search with Exponential, CEFF (TOPAZ), and Goal Eff scoring tables (Beginner and CUS takeover up to 512 cells), plus `NN` / `JavaSafeEff` midgame fallback.
- **Game Reviewer**: Import replay codes/files or pull finished standard games directly from Minesweeper Online (WoM) via the built-in bookmarklet. Grades each move (`Great`, `Best`, `Good`, `Inaccurate`, `Mistake`, `Blunder`), computes isolated-island ZiNi losses, and generates shareable review links.
- **Eff Board Generator**: Screens for boards above a target ZNT (%) using an 8-way heuristic, optional exact DOM verification, a background board pool, and multi-level splitting for rare high-ZNT thresholds.
- **ZNT Distribution Viewer**: Interactive frequency table (1-in-N odds & 95% CI) and zoomable log-scale heatmap (ZNT / CLS axes, with optional split-sample overlay).

---

## Architecture & Repository Layout

`mss-engine` is written in C-style C++20 with custom flat containers, arena/vector pools, and zero-overhead workspace reuse. Only `code/` is maintained as active source; large binary assets, models, and raw shards live outside Git under `bin_source/`.

```text
mss-engine/
├── code/
│   ├── core/                     # Custom containers (vector_pool, flat_hashtable, bit_mask,
│   │                             # dynamic_bitset, grid) & math (combination, poly, rng)
│   ├── game/                     # Game state and incremental Position with pooled caches
│   ├── algo/
│   │   ├── probability_engine/   # ObservedBoard, Basic, Structure, LogicComponent,
│   │   │                         # ShapeSolver (DFS + GraphSolver), Probability, Observe
│   │   ├── winrate_engine/       # 50-50 templates, LongTermRisk, LowRisk / JavaEval,
│   │   │                         # Selection, AnytimeSearch, BruteForce (Normal & Multimask)
│   │   └── thrp_engine/          # ThrPDom, MoveProof, LayoutFilter (JointFilter),
│   │                             # Strategy search, EffOpening & Splitting, NN / JavaSafeEff
│   ├── ui/                       # Native Windows HTTP server, Emscripten Wasm binding, Web UI
│   ├── test/                     # Correctness tests and performance benchmarks
│   └── tools/                    # Offline training, sampling, and catalog generation tools
├── docs/                         # Engineering conventions, research notes, and reports
├── vs/                           # Visual Studio solution and project files
├── build.bat                     # Native Windows MinGW-w64 incremental build script
└── publish.bat                   # Automated main push + Wasm gh-pages deployment script
```

---

## Research & Training Toolchains (`code/tools/`)

| Tool | Purpose | Documentation |
| --- | --- | --- |
| `NN_trainer` | 5-operator C++/CUDA/TensorRT + PyTorch pipeline (`sample`, `train`, `compose`, `evaluate`, `distill`) for Intermediate `16×16 / 40` high-potential (`3BV/DOM > 160%`) ThrP networks | [code/tools/NN_trainer/README.md](code/tools/NN_trainer/README.md) |
| `DOMSampler` | Driver-policy root collection, exact/MC compatible-layout DOM labeling, and prefix ZNT distribution training | [code/tools/DOMSampler/README.md](code/tools/DOMSampler/README.md) |
| `ZNT_Sampler` | CPU-only multi-level splitting sampler for estimating natural Intermediate ZNT tail frequencies | [code/tools/ZNT_Sampler/README.md](code/tools/ZNT_Sampler/README.md) |
| `fifty_fifty_catalog` | Generates the built-in 50-50 pattern catalog from `patterns.csv` (533 templates) | `code/tools/fifty_fifty_catalog/` |
| `NN_replay_export` | Exports neural-network self-play replays for inspection | `code/tools/NN_replay_export/` |

### Research Reports
- [Documentation Index](docs/README.md)
- [ThrP Neural Network Iterations & v5 Report](docs/report/2026-12-09-thrp-model-training-and-evaluation.md)
- [DOMSampler: Estimating Natural Probabilities of High-Efficiency Boards via Splitting](docs/report/DOMSampler-Splitting.md)
- [DOMSampler: Row-by-Row Prefix ZNT Distribution & Training Plan](docs/report/DOMSampler-PrefixSplitting.md)
- [Research Notes & Abandoned Approaches](docs/memory.md)

---

## Building & Running

### 1. Native Windows Desktop App (Local HTTP Server)

The native build enables multi-threaded endgame bruteforce and starts a local HTTP server that opens the UI in your browser.

- **MinGW-w64 (C++20)**: Run `build.bat` (or `build.bat --build-only` to compile without launching).  
  *Note:* `build.bat` defaults to the local toolchain path `D:/codeenvset/mingw64/bin/`. Update `$compiler` and the `mingw32-make.exe` path in `build.bat` to match your environment, or compile all `code/**/*.cpp` excluding `code/tools/` with `-std=gnu++20 -O3 -Icode` and link `-ldbghelp -lws2_32 -lshell32 -luser32 -lole32 -lshlwapi`.
- **Visual Studio**: Open `vs/mss0.16.sln` (kept in sync via `sync_vs.bat`).

### 2. Research Tools

Each tool in `code/tools/` has its own build script and dependency instructions (`build.sh` or `run.bat`). Refer to the tool READMEs linked above.

---

## Acknowledgements

- [davidnhill / JSMinesweeper](https://davidnhill.github.io/JSMinesweeper/index.html) — foundational inspiration for almost every part of this project.
- [clmpk / min-clicks](https://github.com/clmpk/min-clicks) — insightful dynamic programming algorithm for exact minimum clicks (DOM), completing the final piece of the ZiNi-ThrP solver.

---

## License

This project is licensed under the [MIT License](LICENSE).
