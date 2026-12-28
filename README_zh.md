# mss-engine

[English](README.md) | [简体中文](README_zh.md)

`mss-engine` 是一个 C 风格的 C++20 高性能扫雷计算库与网页应用，覆盖胜率求解、效率（ThrP / DOM）分析、对局复盘以及高效率雷图与神经网络研究。在研究范围内，其相对任意其他扫雷求解器在性能与质量上均保持帕累托前沿单调优势。

在线网页版（WebAssembly）：[https://sigmasagittari.github.io/mss-engine/](https://sigmasagittari.github.io/mss-engine/)

支持游玩、盘面分析、布雷编辑与逐手复盘。顶栏可切换效率和胜率环境。本地 HTTP 服务和 WebAssembly Worker 共用 C++20 引擎。

---

## 核心特性与实测表现

### 相对人类顶尖水平

| 领域 | 相对人类顶尖水平 |
| --- | --- |
| 胜率（任意棋盘） | 远超人类顶尖水平 |
| 初级效率 | 远超人类顶尖水平 |
| 中级效率 | 略低于人类顶尖水平 |
| 中级安全效率 | 略低于人类顶尖水平 |
| 高级效率 | 略低于人类顶尖水平 |
| 高级安全效率 | 略高于人类顶尖水平 |
| 自定义效率 | 视情况而定 |

以下胜率、吞吐量和批量 DOM 加速数据来自 0.17 的测试记录。

### 胜率引擎（Winrate Engine）

- 在 100k nodes 的 AnytimeSearch 计算预算下，高级（`30×16`，99 雷）胜率达到 41.35%（95% 置信下界约 41.3%，基于数百万盘实测）。
- 按高级扫雷约 42% 的理论胜率上界估计，[JSMinesweeper](https://davidnhill.github.io/JSMinesweeper/index.html)（最乐观估计 41.1%–41.15%）距上界仍有 0.85%–0.90% 的可优化空间；`mss-engine`（41.35%）将这一差距压缩至 0.65%，相当于把相对该上界的可避免败局减少了约 24%–28%（若真实上界低于 42%，降幅还会更大）。
- 随着搜索深度与节点预算增加，胜率仍可继续提升；在更高雷密度或更大尺寸的盘面上，优势会更加显著。
- 搜索速度方面，网页端（WebAssembly SIMD）约为 100k nodes/s，本地原生部署约为 400k nodes/s。


### 精确概率引擎（Probability Engine）
- 若每步计算全盘精确雷率并点击雷率最低格（朴素贪心），整体吞吐量达到数万盘每秒。
- ShapeSolver 将前沿拆成连通块，把受相同数字约束的格子归为一个等价格组（Box）。计算精确雷率时，少于 35 个 Box 的连通块使用深度优先搜索（`dfs_solver`），其余使用图求解器（`graph_solver`）逐个消去 Box。
- 图求解器用贪心法决定消元顺序，每步只更新受影响的评分。达到 60 个 Box 时，还会比较逐行和逐列扫描的顺序，从三者中选取预计各步状态数之和最小的方案。求解时合并等价的前沿状态，再反向计算各组格子的雷率。

### 效率（ThrP）与批量 DOM 引擎

- **精确 DOM（最少点击数）**：算法源自 [clmpk/min-clicks](https://github.com/clmpk/min-clicks)，在单盘小幅优化的基础上新增了联合筛选 / 批量 DOM（`JointFilter`，基于共享活跃前沿的决策图）。对于来自同一母图的约 100 万张相容摆法，批量 DOM 可带来两位数倍的计算加速。
- **单招证优（MoveProof）**：无需搜索即可直接证明全局最优的单开、双击与独立孤岛走法。
- **神经网络中局策略**：[anchor v2](docs/report/2026-12-28-anchor-v2-w96-slope-model.md) 在标准中级由 W32 自动调节 W96，30 万盘独立终测 **912.95 EXP**，领先 anchor v1 **51.37 ± 11.68**。网页与原生版共用 [network.bin](code/ui/web/network.bin)（3,019,580 字节）。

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

### 胜率环境（Winrate）

- **游玩与分析**：支持最大 `100×100` 自定义盘面、交互式盘面编辑器、128 位十六进制种子复现，以及 JSON / davidnhill 格式导入导出。
- **Anytime 渐进搜索**：实时展示搜索节点数、速度与各层评分历史，支持自定义候选宽度、节点上限以及暂停/继续。
- **残局精确求解**：按相容摆法数阈值自动接管，可选择只求最佳招或检查全部招法。原生版支持多线程，可设置线程上限。
- **长期风险（LTR）与 Observe 诊断**：内置 533 个 50-50 模板目录，支持 Forced/Semi-50-50 检测、假定某格为雷时的本体死猜与封口限制分解，以及单格 `Observe` 各数字结局的概率与子评分。

### 效率环境（Efficiency）

- **ThrP 求解器**：串联 `MoveProof` 证优、根筛联合过滤（`JointFilter`）与残局策略搜索。初级与自定义盘面可分别配置接管条件。初级可选 EXP、CEFF、Target ThrP 和 Zini Match，其余板子统一只留 EXP。选用 Network 时，证优与暴力未接管后，初级提示超出范围，中级自动调节，高级固定 18%，自定义盘固定 14% 且只选必安招，无必安招时交给胜率求解器。所有规格都可手动选择 `JavaSafeEff`。
- **对局复盘（Reviewer）**：支持粘贴录像码、拖入录像文件，或通过内置书签脚本直接导入 Minesweeper Online（WoM）已结束的标准局回放；逐手给出评级（`Great` / `Best` / `Good` / `Inaccurate` / `Mistake` / `Blunder`）、独立孤岛 ZiNi 损失计算及复盘分享链接。
- **Eff Board 高效率盘面生成**：按目标 ZNT 门槛筛选盘面，采用八方向启发式初筛，可选精确 DOM 复核。极罕见雷图的多层分裂采样见独立工具 [ZNT_Sampler](code/tools/ZNT_Sampler/README.md)。
- **ZNT 分布面板**：提供达到下限的 `1 in N` 概率与 95% 置信区间表，以及可缩放的对数色阶热力图（支持 ZNT / CLS 横轴切换与分裂样本叠加）。

---

## 项目架构与目录结构

项目遵循 C 风格 C++20 设计，追求精简、直接与性能优先，核心计算路径采用自定义扁平容器、池化内存和工作区复用。仓库仅维护 `code/` 下的源码，网页自带的模型随源码发布，其他大型模型权重、原始分片与实验归档存放在 `.gitignore` 忽略的 `bin_source/` 目录。

```text
mss-engine/
├── code/
│   ├── core/                     # 自定义容器（vector_pool、flat_hashtable、bit_mask、
│   │                             # dynamic_bitset、grid）与基础数学（组合数、多项式、RNG）
│   ├── game/                     # 对局状态与带池化缓存的增量局面 Position
│   ├── algo/
│   │   ├── probability_engine/   # 观测盘面、基础推理、结构拆分、逻辑块、
│   │   │                         # 形状求解器（DFS + GraphSolver）、概率投影与 Observe
│   │   ├── winrate_engine/       # 50-50 模板库、长期风险、LowRisk / LiteEval、
│   │   │                         # 选招、AnytimeSearch、精确暴力接管
│   │   └── thrp_engine/          # Dom、MoveProof、联合筛选（JointFilter）、
│   │                             # 策略搜索、EffBoardGen、NN / JavaSafeEff
│   ├── ui/                       # Windows 原生 HTTP 服务、Emscripten Wasm 绑定与网页前端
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
| `DOMSampler` | 从驾驶员实战对局采集公开根，对相容雷图做精确 / 蒙特卡洛 DOM 标注，并用于固定展开顺序下的前缀 ZNT 分布建模 | [code/tools/DOMSampler/README.md](code/tools/DOMSampler/README.md) |
| `ZNT_Sampler` | 纯 CPU 多层换雷分裂采样器，用于无偏估计中级和高级空盘极高 ZNT 尾部的自然概率分布 | [code/tools/ZNT_Sampler/README.md](code/tools/ZNT_Sampler/README.md) |
| `fifty_fifty_catalog` | 根据 `patterns.csv`（533 个模板）生成引擎内置的 50-50 模板表 | `code/tools/fifty_fifty_catalog/` |
| `NN_replay_export` | 导出神经网络逐招对局回放 | `code/tools/NN_replay_export/` |

### 研究报告与文档

- [文档索引](docs/README.md)
- [ThrP `anchor v2`（W96-B4 斜率条件模型）报告](docs/report/2026-12-28-anchor-v2-w96-slope-model.md)
- [ThrP `anchor v1` 单图多首招训练与评测报告](docs/report/2026-12-27-anchor-v1-single-board-exp.md)
- [ThrP 历代模型与 v5 定版报告](docs/report/2026-12-09-thrp-model-training-and-evaluation.md)
- [DOMSampler 分裂采样与自然概率估计](docs/report/DOMSampler-Splitting.md)
- [DOMSampler 逐行前缀的 ZNT 分布与训练方案](docs/report/DOMSampler-PrefixSplitting.md)
- [扫雷研究备忘（DOM 打法输入与已放弃方案）](docs/memory.md)

---

## 构建与运行

### 1. 编译 Windows 原生桌面版（本地 HTTP 服务）

原生版支持多线程残局暴力接管，启动后会自动开启本地服务并打开浏览器界面。

- **MinGW-w64（C++20）**：Windows 下使用 PowerShell 和安装在 `D:/codeenvset/mingw64` 的 MinGW-w64。双击 `build.bat` 编译并启动。仅编译用 `build.bat --build-only`。从仓库根目录运行 `build-mingw/mss018.exe`，以便读取 `code/ui/web/` 及其中的共享模型。
  注：`build.bat` 默认使用本机路径 `D:/codeenvset/mingw64/bin/`，在其他机器上构建请按需修改脚本中的编译器与 `mingw32-make.exe` 路径；或手动将 `code/` 下除 `code/tools/`、`code/test/` 和 `code/ui/wasm_entry.cpp` 外的全部 `.cpp` 以 `-std=c++20 -O2 -march=x86-64 -Icode` 编译，并链接 `-ldbghelp -lws2_32 -lshell32 -luser32 -lole32 -lshlwapi`。
- **Visual Studio**：打开 `vs/mss0.16.sln`（源码增删后可通过 `sync_vs.bat` 同步工程文件）。

### 2. 构建与发布 WebAssembly

静态部署时先激活 Emscripten，运行 `python code/ui/build_wasm.py`，再用 HTTP 服务托管 `code/ui/web/`。传入目录参数可单独指定 JS 和 WASM 的输出位置。发布专用参数 `--publish` 会构建完整站点并推送至 origin/gh-pages。`publish.bat` 还会提交改动并推送 main，使用前请检查工作区。

### 3. 构建研究工具

各工具与主程序分开构建。使用 `g++ -std=c++20 -O2 -Wall -Wextra -Icode`，链接 code/core、code/game 和 code/algo 下的引擎源码。

- **fifty_fifty_catalog** 接收 patterns.csv 和输出头文件路径。建议先生成到临时目录，与引擎内的模板目录比对。
- **[NN_trainer](code/tools/NN_trainer/README.md)** 提供采样、评估、蒸馏和 Python 训练脚本。运行 build.sh 前将 ORT_DIR 指向 ONNX Runtime GPU。单策略评估支持 CPU 直接读取 .f32。推理工具仍需链接 ONNX Runtime、CUDA 运行库和 zlib，运行时 DLL 版本需与头文件匹配。
- **NN_replay_export** 用 `--policy w64.f32 --board FILE --out replay.html` 导出回放。链接上述推理库及 NN_trainer 下的 infer_reservoir.cpp、game_play.cpp、parallel_game_runner.cpp 和 composer.cpp。
- **[DOMSampler](code/tools/DOMSampler/README.md)** 先用 sample-roots 生成根局面，再运行 sample-dom。已有根局面可用 `build.sh --cpu` 构建无需网络推理的版本。
- **[ZNT_Sampler](code/tools/ZNT_Sampler/README.md)** 自带分裂采样实现。Windows 可用 run.bat，单独启动采样器时请在专用输出目录运行。

模型导出与权重格式见 [NN_trainer 使用说明](code/tools/NN_trainer/README.md)。

[文档索引](docs/README.md) · [MIT 许可证](LICENSE)

---

## 致谢

- [davidnhill / JSMinesweeper](https://davidnhill.github.io/JSMinesweeper/index.html) —— 本项目几乎所有工作的出发点与重要启发来源。
- [clmpk / min-clicks](https://github.com/clmpk/min-clicks) —— 极具启发性的最少点击数（DOM）动态规划算法，补齐了 ZiNi-ThrP 求解的最后一环。

---

## 开源协议

本项目基于 [MIT License](LICENSE) 开源。
