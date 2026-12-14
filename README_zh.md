# mss-engine

[English](README.md) | [简体中文](README_zh.md)

`mss-engine`（当前版本 `0.17`）是一个 C 风格的 C++20 高性能扫雷计算库与网页应用，覆盖胜率求解、效率（ThrP / DOM）分析、对局复盘以及高效率雷图与神经网络研究。在研究范围内，其相对任意其他扫雷求解器在性能与质量上均保持帕累托前沿单调优势。

在线网页版（WebAssembly）：[https://sigmasagittari.github.io/mss-engine/](https://sigmasagittari.github.io/mss-engine/)  
直达工作区：[效率（Efficiency）](https://sigmasagittari.github.io/mss-engine/efficiency/) · [胜率（Winrate）](https://sigmasagittari.github.io/mss-engine/winrate/)

---

## 核心特性与实测表现

### 相对人类顶尖水平

| 领域 | 相对人类顶尖水平 |
| --- | --- |
| 胜率（任意棋盘） | 远超人类顶尖水平 |
| 初级效率 | 远超人类顶尖水平 |
| 中级效率 | 略低于人类顶尖水平 |
| 高级效率 | 尚未实现 |

### 胜率引擎（Winrate Engine）
- 在 100k nodes 的 AnytimeSearch 计算预算下，高级（`30×16`，99 雷）胜率达到 41.35%（95% 置信下界约 41.3%，基于数百万盘实测）。
- 按高级扫雷约 42% 的理论胜率上界估计，[JSMinesweeper](https://davidnhill.github.io/JSMinesweeper/index.html)（最乐观估计 41.1%–41.15%）距上界仍有 0.85%–0.90% 的可优化空间；`mss-engine`（41.35%）将这一差距压缩至 0.65%，相当于把相对该上界的可避免败局减少了约 24%–28%（若真实上界低于 42%，降幅还会更大）。
- 随着搜索深度与节点预算增加，胜率仍可继续提升；在更高雷密度或更大尺寸的盘面上，优势会更加显著。
- 搜索速度方面，网页端（WebAssembly SIMD）约为 100k nodes/s，本地原生部署约为 400k nodes/s。

### 精确概率引擎（Probability Engine）
- 若每步计算全盘精确雷率并点击雷率最低格（朴素贪心），整体吞吐量达到数万盘每秒。
- 采用两级精确求解架构：先将前沿拆分为连通块与等价格组（Box），常规局面由轻量级 DFS（`dfs_solver`）快速求解；当盘面复杂度升高或面对极端人工构造盘面时，自动回退至图论前沿切边 / 变量消元概率求解器（`graph_solver`，支持 `Auto` 与 `AutoSA` 消元顺序）。在单位时间内可求解的盘面复杂度上单调优于其他现有求解器。

### 效率（ThrP）与批量 DOM 引擎
- **精确 DOM（最少点击数）**：算法源自 [clmpk/min-clicks](https://github.com/clmpk/min-clicks)，在单盘小幅优化的基础上新增了联合筛选 / 批量 DOM（`JointFilter`，基于共享活跃前沿的决策图）。对于来自同一母图的约 100 万张相容摆法，批量 DOM 可带来两位数倍的计算加速。
- **单招证优（MoveProof）**：无需搜索即可直接证明全局最优的单开、双击与独立孤岛走法。
- **神经网络中局策略**：当前内置权重为 `v3-tau`（适用于中级 `16×16`、40 雷），基于策略改进定理（Policy Improvement Theorem），通过蒙特卡洛续打评估候选招并迭代训练得到，实战表现显著优于 davidnhill 的 `JavaSafeEff`。目前正围绕训练方差瓶颈研发下一代网络，离线迭代记录（已至 v5）与分裂采样方案见 [`docs/README.md`](docs/README.md)。

### ZNT 分布与极罕见雷图采样
- 内置大规模精确 DOM 自然采样频率表：初级 172 亿盘、中级 8.96 亿盘、高级 9,919 万盘；并结合严格无偏的多层分裂采样估计（82,252 棵独立母树），将中级高 ZNT 尾部概率分布延伸至极罕见区间：
  - `ZNT ≥ 220%`：`4.829 × 10⁻⁸`（约 2,071 万分之一），标准误 `1.46 × 10⁻⁹`（相对标准误 3.01%）
  - `ZNT ≥ 250%`：`4.933 × 10⁻¹⁴`（约 20.3 万亿分之一），标准误 `3.44 × 10⁻¹⁵`（相对标准误 6.98%）
  - `ZNT ≥ 260%`：`2.264 × 10⁻¹⁶`（约 `4.42 × 10¹⁵` 分之一），标准误 `3.30 × 10⁻¹⁷`（相对标准误 14.59%）
  - `ZNT ≥ 270%`：`1.042 × 10⁻¹⁸`（约 `9.60 × 10¹⁷` 分之一），标准误 `6.41 × 10⁻¹⁹`（相对标准误 61.57%）
- `ZNT ≥ 250%` 的极高效率盘面仅具学术研究兴趣意义，实战中几乎不可能遇到。

---

## 网页版与桌面端功能

界面支持汉语、English、Tiếng Việt 三语切换，可编译为纯前端 WebAssembly 静态站点（Web Worker 异步求解），也可编译为 Windows 原生本地服务（支持多线程残局暴力接管）。

### 胜率工作区（Winrate）
- **游玩与分析**：支持最大 `100×100` 自定义盘面、交互式盘面编辑器、128 位十六进制种子复现，以及 JSON / davidnhill 格式导入导出。
- **Anytime 渐进搜索**：实时展示搜索节点数、速度与各层评分历史，支持自定义候选宽度、节点上限以及暂停/继续。
- **残局精确暴力接管**：合法摆法数低于阈值时自动接管（内置 Normal 与 Multimask 后端，原生版支持多线程）。
- **长期风险（LTR）与 Observe 诊断**：内置 533 个 50-50 模板目录，支持 Forced/Semi-50-50 检测、假定某格为雷时的本体死猜与封口限制分解，以及单格 `Observe` 各数字结局的概率与子评分。

### 效率工作区（Efficiency）
- **ThrP 求解器**：串联 `MoveProof` 证优、根筛联合过滤（`JointFilter`）与残局策略搜索，支持指数表（Exponential）、CEFF (TOPAZ)、Goal Eff 三种评分口径（支持初级接管及最大 512 格的 CUS 接管），中局可选择 `NN` 或 `JavaSafeEff` 回退。
- **对局复盘（Reviewer）**：支持粘贴录像码、拖入录像文件，或通过内置书签脚本直接导入 Minesweeper Online（WoM）已结束的标准局回放；逐手给出评级（`Great` / `Best` / `Good` / `Inaccurate` / `Mistake` / `Blunder`）、独立孤岛 ZiNi 损失计算及复盘分享链接。
- **Eff Board 高效率盘面生成**：按目标 ZNT 门槛筛选盘面，结合八方向启发式初筛、可选精确 DOM 复核、后台盘面池以及面向超高门槛的多层分裂采样。
- **ZNT 分布面板**：提供达到下限的 `1 in N` 概率与 95% 置信区间表，以及可缩放的对数色阶热力图（支持 ZNT / CLS 横轴切换与分裂样本叠加）。

---

## 项目架构与目录结构

项目遵循 C 风格 C++20 设计，追求精简、直接与性能优先，核心计算路径采用自定义扁平容器、池化内存和工作区复用。仓库仅维护 `code/` 下的源码，大型模型权重、原始分片与实验归档存放在 `.gitignore` 忽略的 `bin_source/` 目录。

```text
mss-engine/
├── code/
│   ├── core/                     # 自定义容器（vector_pool、flat_hashtable、bit_mask、
│   │                             # dynamic_bitset、grid）与基础数学（组合数、多项式、RNG）
│   ├── game/                     # 对局状态与带池化缓存的增量局面 Position
│   ├── algo/
│   │   ├── probability_engine/   # 观测盘面、基础推理、结构拆分、逻辑块、
│   │   │                         # 形状求解器（DFS + GraphSolver）、概率投影与 Observe
│   │   ├── winrate_engine/       # 50-50 模板库、长期风险、LowRisk / JavaEval、
│   │   │                         # 选招、AnytimeSearch、精确暴力接管（Normal / Multimask）
│   │   └── thrp_engine/          # ThrPDom、MoveProof、联合筛选（JointFilter）、
│   │                             # 策略搜索、EffOpening 与分裂采样、NN / JavaSafeEff
│   ├── ui/                       # Windows 原生 HTTP 服务、Emscripten Wasm 绑定与网页前端
│   ├── test/                     # 正确性回归测试与性能基准
│   └── tools/                    # 离线训练、采样与模板生成工具链
├── docs/                         # 工程规范、研究备忘与实验报告
├── vs/                           # Visual Studio 解决方案与工程文件
├── build.bat                     # Windows MinGW-w64 增量构建脚本
└── publish.bat                   # 主线推送与 Wasm 自动发布到 gh-pages 的脚本
```

---

## 研究与训练工具链（`code/tools/`）

| 工具 | 用途 | 文档 |
| --- | --- | --- |
| `NN_trainer` | 面向中级 `16×16 / 40` 雷高潜盘（`3BV/DOM > 160%`）的五算子训练闭环（`sample` / `train` / `compose` / `evaluate` / `distill`），基于 C++/CUDA/TensorRT + PyTorch | [code/tools/NN_trainer/README.md](code/tools/NN_trainer/README.md) |
| `DOMSampler` | 从驾驶员实战对局采集公开根，对相容雷图做精确 / 蒙特卡洛 DOM 标注，并用于逐行前缀 ZNT 分布建模 | [code/tools/DOMSampler/README.md](code/tools/DOMSampler/README.md) |
| `ZNT_Sampler` | 纯 CPU 多层换雷分裂采样器，用于无偏估计中级空盘极高 ZNT 尾部的自然概率分布 | [code/tools/ZNT_Sampler/README.md](code/tools/ZNT_Sampler/README.md) |
| `fifty_fifty_catalog` | 根据 `patterns.csv`（533 个模板）生成引擎内置的 50-50 模板表 | `code/tools/fifty_fifty_catalog/` |
| `NN_replay_export` | 导出神经网络逐招对局回放 | `code/tools/NN_replay_export/` |

### 研究报告与文档
- [文档索引](docs/README.md)
- [ThrP 历代模型与 v5 定版报告](docs/report/2026-12-09-thrp-model-training-and-evaluation.md)
- [DOMSampler 分裂采样与自然概率估计](docs/report/DOMSampler-Splitting.md)
- [DOMSampler 逐行前缀的 ZNT 分布与训练方案](docs/report/DOMSampler-PrefixSplitting.md)
- [扫雷研究备忘（DOM 打法输入与已放弃方案）](docs/memory.md)

---

## 构建与运行

### 1. 编译 Windows 原生桌面版（本地 HTTP 服务）

原生版支持多线程残局暴力接管，启动后会自动开启本地服务并打开浏览器界面。

- **MinGW-w64（C++20）**：运行 `build.bat`（仅编译不启动可加 `--build-only`）。  
  注：`build.bat` 默认使用本机路径 `D:/codeenvset/mingw64/bin/`，在其他机器上构建请按需修改脚本中的编译器与 `mingw32-make.exe` 路径；或手动将 `code/` 下除 `code/tools/` 外的全部 `.cpp` 以 `-std=gnu++20 -O3 -Icode` 编译，并链接 `-ldbghelp -lws2_32 -lshell32 -luser32 -lole32 -lshlwapi`。
- **Visual Studio**：打开 `vs/mss0.16.sln`（源码增删后可通过 `sync_vs.bat` 同步工程文件）。

### 2. 构建研究工具

`code/tools/` 下各工具均配有独立构建脚本（`build.sh` 或 `run.bat`）与依赖说明，具体用法见上表对应的 README。

---

## 致谢

- [davidnhill / JSMinesweeper](https://davidnhill.github.io/JSMinesweeper/index.html) —— 本项目几乎所有工作的出发点与重要启发来源。
- [clmpk / min-clicks](https://github.com/clmpk/min-clicks) —— 极具启发性的最少点击数（DOM）动态规划算法，补齐了 ZiNi-ThrP 求解的最后一环。

---

## 开源协议

本项目基于 [MIT License](LICENSE) 开源。
