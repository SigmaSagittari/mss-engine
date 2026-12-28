# mss-engine

[English](README.md) | [简体中文](README_zh.md)

`mss-engine` (v0.18) is a high-performance, C-style C++20 Minesweeper computational library and web application for win-rate solving, efficiency (ThrP / DOM) analysis, replay review, and high-efficiency board research. Within its scope, it strictly dominates all other Minesweeper solvers on the performance–quality Pareto frontier.

Live Web App (WebAssembly): [https://sigmasagittari.github.io/mss-engine/](https://sigmasagittari.github.io/mss-engine/)

Minesweeper for play, position analysis, board editing and replay review. The local HTTP server and the WebAssembly worker use the same C++20 engine. Select efficiency or win rate in the toolbar.

---

## Highlights & Benchmarks

### Strength vs. Top Human Play

| Domain | Relative to Top Humans |
| --- | --- |
| Winrate (any board) | Far above top human level |
| Beginner Efficiency | Far above top human level |
| Intermediate Efficiency | Slightly below top human level |
| Intermediate Safe Efficiency | Slightly below top human level |
| Expert Efficiency | Slightly below top human level |
| Expert Safe Efficiency | Slightly above top human level |
| Custom Efficiency | Depends on board |

The win rates, throughput figures and batch DOM speedups below were measured for v0.17.

### Winrate Engine

- Reaches a 41.35% Expert (`30×16`, 99 mines) win rate at a 100k-node AnytimeSearch budget (95% confidence lower bound about 41.3%, benchmarked across millions of games).
- Relative to the estimated theoretical upper bound of 42% for Expert, [JSMinesweeper](https://davidnhill.github.io/JSMinesweeper/index.html) (most optimistic estimate about 41.1%–41.15%) leaves a 0.85%–0.90% gap to optimal play; `mss-engine` (41.35%) narrows this gap to 0.65% — cutting avoidable losses relative to the approximately 42% ceiling by roughly 24%–28% (and even more if the true ceiling lies below 42%).
- Win rate continues to scale with larger node budgets, and the gap widens further on higher-density or larger boards.
- Search throughput is roughly 100k nodes/s in the browser (WebAssembly SIMD) and 400k nodes/s in native local deployment.


### Exact Probability Engine
- Full-board exact mine probability evaluation with naive minimum-probability greedy play runs at tens of thousands of games per second.
- ShapeSolver groups frontier cells into connected components and collects cells with identical constraints into boxes. For exact mine probabilities, it uses depth-first search (`dfs_solver`) for components with fewer than 35 boxes and variable elimination (`graph_solver`) for larger components.
- The graph solver builds a greedy elimination order by updating only the scores affected by each step. With 60 or more boxes, it also considers row and column scans and chooses the order with the lowest estimated total state count. It merges equivalent frontier states and uses a backward pass to compute the mine probability for each box.

### Efficiency (ThrP) & Batch DOM Engine

- **Exact DOM (minimum clicks)**: Built on the DP algorithm from [clmpk/min-clicks](https://github.com/clmpk/min-clicks) with single-board optimizations, plus a Joint Filter (batch DOM) engine using a shared active-frontier decision diagram. On ~1M compatible layouts sharing the same parent board, batch DOM achieves a double-digit (tens of times) speedup.
- **MoveProof**: Proves globally optimal single opens, chords, and isolated-island plays directly without exhaustive search.
- **Neural network midgame**: [anchor v2](docs/report/2026-12-28-anchor-v2-w96-slope-model.md) uses W32 to adjust W96 automatically on standard Intermediate boards, scoring **912.95 EXP** on 300,000 independent boards (**+51.37 ± 11.68** over anchor v1). Both builds share [network.bin](code/ui/web/network.bin) (3,019,580 bytes).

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

### Winrate

- **Play & Analysis**: Custom boards up to `100×100`, interactive cell editor, deterministic 128-bit hex seeds, and JSON / davidnhill board import & export.
- **Anytime Tree Search**: Progressive depth search with live node count, speed, depth history, configurable widths/budgets, and pause/resume controls.
- **Exact endgame search**: Set the compatible-layout threshold for automatic takeover and choose between finding the best move and checking all moves. Native builds support a configurable thread limit.
- **Long-Term Risk (LTR) & Observe Diagnostics**: Built-in catalog of 533 50-50 patterns for Forced/Semi-50-50 detection and conditional risk breakdown, alongside exact per-outcome `Observe` probabilities and child scores.

### Efficiency

- **ThrP Solver**: Combines `MoveProof`, exact root filtering (`JointFilter`), and strategy search. Beginner and custom boards have separate takeover settings. Beginner offers EXP, CEFF, Target ThrP and Zini Match; all other boards use EXP. After proofs and brute force, Network reports out of range on Beginner, adapts automatically on Intermediate, uses a fixed 18% setting on Expert, and ranks only guaranteed safe moves at 14% on custom boards, switching to WinRate when none exist. You can select `JavaSafeEff` on any board.
- **Game Reviewer**: Import replay codes/files or pull finished standard games directly from Minesweeper Online (WoM) via the built-in bookmarklet. Grades each move (`Great`, `Best`, `Good`, `Inaccurate`, `Mistake`, `Blunder`), computes isolated-island ZiNi losses, and generates shareable review links.
- **Eff Board generator**: Screen boards at a target ZNT using eight scan orders and optional exact DOM verification. The standalone [ZNT_Sampler](code/tools/ZNT_Sampler/README.md) uses multi-level splitting to study rare boards.
- **ZNT Distribution Viewer**: Interactive frequency table (1-in-N odds & 95% CI) and zoomable log-scale heatmap (ZNT / CLS axes, with optional split-sample overlay).

---

## Architecture & Repository Layout

`mss-engine` is written in C-style C++20 with custom flat containers, arena/vector pools, and zero-overhead workspace reuse. Only `code/` is maintained as active source; the web model ships with the application. Large experimental models and raw shards live outside Git under `bin_source/`.

```text
mss-engine/
├── code/
│   ├── core/                     # Custom containers (vector_pool, flat_hashtable, bit_mask,
│   │                             # dynamic_bitset, grid) & math (combination, poly, rng)
│   ├── game/                     # Game state and incremental Position with pooled caches
│   ├── algo/
│   │   ├── probability_engine/   # ObservedBoard, Basic, Structure, LogicComponent,
│   │   │                         # ShapeSolver (DFS + GraphSolver), Probability, Observe
│   │   ├── winrate_engine/       # 50-50 templates, LongTermRisk, LowRisk / LiteEval,
│   │   │                         # Selection, AnytimeSearch, BruteForce
│   │   └── thrp_engine/          # Dom, MoveProof, JointFilter,
│   │                             # Strategy search, EffBoardGen, NN / JavaSafeEff
│   ├── ui/                       # Native Windows HTTP server, Emscripten Wasm binding, Web UI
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
| `ZNT_Sampler` | CPU-only multi-level splitting sampler for estimating natural Intermediate and Expert ZNT tail frequencies | [code/tools/ZNT_Sampler/README.md](code/tools/ZNT_Sampler/README.md) |
| `fifty_fifty_catalog` | Generates the built-in 50-50 pattern catalog from `patterns.csv` (533 templates) | `code/tools/fifty_fifty_catalog/` |
| `NN_replay_export` | Exports neural-network self-play replays for inspection | `code/tools/NN_replay_export/` |

### Research Reports

- [Documentation Index](docs/README.md)
- [ThrP `anchor v2` (W96-B4 Slope-Conditioned Model) Report](docs/report/2026-12-28-anchor-v2-w96-slope-model.md)
- [ThrP `anchor v1` Single-Board Multi-First-Move Report](docs/report/2026-12-27-anchor-v1-single-board-exp.md)
- [ThrP Neural Network Iterations & v5 Report](docs/report/2026-12-09-thrp-model-training-and-evaluation.md)
- [DOMSampler: Estimating Natural Probabilities of High-Efficiency Boards via Splitting](docs/report/DOMSampler-Splitting.md)
- [DOMSampler: Row-by-Row Prefix ZNT Distribution & Training Plan](docs/report/DOMSampler-PrefixSplitting.md)
- [Research Notes & Abandoned Approaches](docs/memory.md)

---

## Building & Running

### 1. Native Windows Desktop App (Local HTTP Server)

The native build enables multi-threaded endgame bruteforce and starts a local HTTP server that opens the UI in your browser.

- **MinGW-w64 (C++20)**: On Windows, run `build.bat` with PowerShell and MinGW-w64 installed under `D:/codeenvset/mingw64`. Use `build.bat --build-only` to compile without launching. Run `build-mingw/mss018.exe` from the repository root so it can serve `code/ui/web/` and load the shared network weights.
  *Note:* `build.bat` defaults to the local toolchain path `D:/codeenvset/mingw64/bin/`. Update `$compiler` and the `mingw32-make.exe` path in `build.bat` to match your environment, or compile all `code/**/*.cpp` excluding `code/tools/`, `code/test/` and `code/ui/wasm_entry.cpp` with `-std=c++20 -O2 -march=x86-64 -Icode` and link `-ldbghelp -lws2_32 -lshell32 -luser32 -lole32 -lshlwapi`.
- **Visual Studio**: Open `vs/mss0.16.sln` (kept in sync via `sync_vs.bat`).

### 2. WebAssembly build and deployment

For static hosting, activate Emscripten, run `python code/ui/build_wasm.py` and serve `code/ui/web/` over HTTP. An optional positional directory redirects the generated JS and WASM. For releases only, `--publish` builds a complete site and pushes to origin/gh-pages. Review local changes before using `publish.bat`, which also commits changes and pushes main.

### 3. Research Tools

Build these separately from the application. Use `g++ -std=c++20 -O2 -Wall -Wextra -Icode` and link engine sources from code/core, code/game and code/algo.

- **fifty_fifty_catalog** takes patterns.csv and an output header path. Compare the generated catalog with the engine header before replacing it.
- **[NN_trainer](code/tools/NN_trainer/README.md)** provides sampling, evaluation, distillation and Python training. Use build.sh with ORT_DIR pointing to ONNX Runtime GPU. Single-policy evaluation accepts raw .f32 on CPU. The inference binaries still link ONNX Runtime, CUDA runtime and zlib. Match runtime DLLs to the headers.
- **NN_replay_export** produces HTML from `--policy w64.f32 --board FILE --out replay.html`. Link the same inference libraries and NN_trainer's infer_reservoir.cpp, game_play.cpp, parallel_game_runner.cpp and composer.cpp.
- **[DOMSampler](code/tools/DOMSampler/README.md)** uses sample-roots followed by sample-dom. The CPU-only build (`build.sh --cpu`) processes existing roots without neural inference.
- **[ZNT_Sampler](code/tools/ZNT_Sampler/README.md)** includes its own splitting implementation. Use run.bat on Windows. Run the sampler from a dedicated output directory.

See [NN_trainer](code/tools/NN_trainer/README.md) for the weight format and export instructions.

[Documentation](docs/README.md) · [MIT license](LICENSE)

---

## Acknowledgements

- [davidnhill / JSMinesweeper](https://davidnhill.github.io/JSMinesweeper/index.html) — foundational inspiration for almost every part of this project.
- [clmpk / min-clicks](https://github.com/clmpk/min-clicks) — insightful dynamic programming algorithm for exact minimum clicks (DOM), completing the final piece of the ZiNi-ThrP solver.

---

## License

This project is licensed under the [MIT License](LICENSE).
