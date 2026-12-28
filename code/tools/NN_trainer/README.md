# NN_trainer — ThrP 神经网络训练与迭代系统

面向 16×16、40 雷高潜效率扫雷（`3BV/DOM > 160%`，固定首格 `(0,0)` 开局）的策略迭代工具链。

整个系统围绕五个顶层算子组织，所有扫雷对局与 GPU 批推理留在纯 C++ 中共享同一套底座，Python 只负责读取落盘样本做 PyTorch 训练并自动导出校验部署模型：

| 算子 | 输入 | 输出 | 实现侧 |
| --- | --- | --- | --- |
| 1. 采样 (`sample`) | 单网 `.onnx` | `THRPNN1` 分片目录 | C++ (`nn_trainer`) |
| 2. 训练 (`train`) | `THRPNN1` 数据（+ 可选初始 `.pt`） | 单网 `.pt` + `.onnx` | Python (`train/train.py`) |
| 3. 合成 (`compose`) | 主网 `.onnx` + 可选副网 `.onnx` + 合成参数 | 合成策略 `.json` | C++ (`nn_trainer`) |
| 4. 评分 (`evaluate`) | `.onnx`、`.json` 或单策略 `.f32` | 闭环评测报告 `.json` | C++ (`nn_trainer`) |
| 5. 蒸馏 (`distill`) | 任意教师策略（`.onnx` 或 `.json`） | 单网 `.pt` + `.onnx` | C++ 自对弈 + Python 训练 (`distill.sh`) |

典型的一代迭代链路：

```text
上一代冠军 .onnx
  ─(sample)──▶ THRPNN1 数据 ─(train)──▶ 新候选单网 (.pt + .onnx)
                                            │
                          ─(compose)────────┴─▶ 双网融合 / tau 回退 / D4 策略 (.json)
                                                    │
                          ─(evaluate)───────────────┼─▶ 同盘配对闭环验收
                                                    ▼
                          ─(distill)──────────────▶ 压缩回极速单网 (.pt + .onnx) ─▶ 下一代 sample
```

超过两个模型需要融合时，按二叉树两两合成并蒸馏回单网，不嵌套合成策略。

## 目录结构

```text
code/tools/NN_trainer/
├── policy.h                      # 策略数据类型：SingleNet / CombineParams / CompositePolicy / Policy
├── infer_reservoir.{h,cpp}       # 共享底座：GPU 批推理储藏室（CUDA / TensorRT 双缓冲、单网与合成/D4 推理）
├── game_play.{h,cpp}             # 共享底座：高潜开局、对局推进、MoveProof/MicroThrP、候选与 9 维特征提取
├── parallel_game_runner.{h,cpp}  # 共享底座：多线程并行对局调度（编译期模板回调）
├── compatible_layouts.h          # 枚举与当前盘面相容的雷图
├── sampler.{h,cpp}               # 算子 1：每步 10% 抽样 + 相容雷图池 + 40,000 次 Adaptive CRN + 乱序落盘
├── evaluator.{h,cpp}             # 算子 4：单策略/双策略同盘配对闭环评分与报告回放
├── composer.{h,cpp}              # 算子 3：合成策略构造、校验与 JSON 读写
├── distiller.{h,cpp}             # 算子 5 前半段：教师自对弈写无压缩紧凑临时样本
├── main.cpp                      # 统一原生命令行入口（sample / evaluate / compose / distill-collect）
├── build.sh                      # 唯一 C++ 构建脚本（Windows -march=x86-64，Linux -march=native）
├── distill.sh                    # 一键蒸馏脚本（串联 distill-collect 与 train/distill.py，自动清理临时样本）
└── train/                        # 极薄 Python 纯训练层（不含任何闭环推理）
    ├── model.py                  # SingleNet 网络结构、D4 变换表、Exp / Ceff 标签计算
    ├── read_shards.py            # THRPNN1 分片读取与校验（目录/单文件通吃，兼容历史 24 平面/14 标量块）
    ├── export_cpp.py             # 导出桌面与 Wasm 共用的 network.bin
    ├── export_onnx.py            # 自动导出 FP16 分头 ONNX、图与数值校验、时间戳双文件发布
    ├── train.py                  # 算子 2：离线训练 Exp / Ceff 单网
    └── distill.py                # 算子 5 后半段：读紧凑样本在 GPU 还原平面与 D4，蒸馏出单网
```

## 环境与构建

原生程序依赖 GCC（C++20）、zlib、ONNX Runtime GPU 与 CUDA 运行库；训练与蒸馏依赖支持 CUDA 的 PyTorch、NumPy、ONNX 和 ONNX Runtime。

将 `ORT_DIR` 指向包含 `include/` 与 `lib/` 的 ONNX Runtime GPU 目录，若默认库路径找不到 CUDA 运行库，通过 `CUDART_LIB` 指定对应动态库：

```bash
ORT_DIR=/path/to/onnxruntime-gpu CUDART_LIB=/path/to/cudart bash code/tools/NN_trainer/build.sh
```

- 默认输出 `bin_source/NN_trainer/nn_trainer`（Windows 自动加 `.exe`），可用 `NN_TRAINER=/custom/path` 覆盖。
- Windows 使用 Git Bash + MinGW 运行时，确保 MinGW、ONNX Runtime GPU 与 CUDA 的 DLL 目录在 `PATH` 前部；Linux 确保动态链接器能找到匹配的 CUDA / cuDNN（使用 `--backend trt` 时还需 TensorRT 动态库）。

## 五算子用法

以下命令均在仓库根目录执行（Windows 将 `nn_trainer` 换为 `nn_trainer.exe`）。

### 原生命令公共选项

`sample`、`evaluate`、`distill-collect`（及 `distill.sh`）共享以下运行选项：

| 选项 | 默认值 | 说明 |
| --- | --- | --- |
| `--backend` | `cuda` | 推理后端：`cuda` 或 `trt`（TensorRT） |
| `--device` | `0` | CUDA 设备编号 |
| `--batch-size` | `256` | 单批最大推理盘面数 |
| `--reservoir` | `1024` | 推理储藏室待打包队列上限 |
| `--trt-cache` | `trt-cache` | TensorRT 引擎缓存目录 |
| `--workers` | `15` | CPU 扫雷工作线程数 |

### 1. 采样 (`sample`)

按目标累计样本数采集 `THRPNN1` 分片；中断后指向同一 `--out-dir` 即可按已有正式分片数自动续跑，达到目标直接返回：

```bash
bin_source/NN_trainer/nn_trainer sample \
  --model bin_source/NN_trainer/v4/models/W64-B2-v4.split.fp16.onnx \
  --out-dir bin_source/NN_trainer/raw_data/v4_shards \
  --target-samples 20000 \
  --backend trt
```

### 2. 训练 (`train`)

`--shards` 可传分片目录或合并后的单个 `.bin` 文件；`--objective` 支持 `exp` 或 `ceff`；`--warm-start` 可选，指定后从已有 `.pt` 热启动继续训练：

```bash
python code/tools/NN_trainer/train/train.py \
  --shards bin_source/NN_trainer/raw_data/v3/v3-1corner-20000.bin \
  --objective exp \
  --warm-start bin_source/NN_trainer/v3/models/W64-B2-v3.pt \
  --lr 1e-4 --epochs 36 \
  --out-dir bin_source/NN_trainer/v4/runs \
  --name w64_warm1e4
```

从头训练更大网络示例：

```bash
python code/tools/NN_trainer/train/train.py \
  --shards bin_source/NN_trainer/raw_data/v3/v3-1corner-20000.bin \
  --objective exp \
  --width 128 --blocks 4 --lr 5e-4 --epochs 48 \
  --out-dir bin_source/NN_trainer/v4/runs \
  --name w128_scratch
```

### 3. 合成 (`compose`)

将 1 个或 2 个单网 `.onnx` 组合成策略 JSON。双网时先按 `--d4` 决定是否各自做 8 折对称平均，再计算 $\alpha z_1 + (1 - \alpha) z_2$，最后给副网 `nn2` 评分最高的存活招加上 $\tau$；省略 `--nn2` 时仅对主网启用 `--d4` 后处理：

```bash
# 双网融合 + D4 八折对称
bin_source/NN_trainer/nn_trainer compose \
  --nn1 bin_source/NN_trainer/v4/runs/w128_scratch.onnx \
  --nn2 bin_source/NN_trainer/v4/models/W64-B2-v4.split.fp16.onnx \
  --alpha 0.65 --tau 0 --d4 \
  --out bin_source/NN_trainer/v4/runs/blend.json

# 单网启用 D4
bin_source/NN_trainer/nn_trainer compose \
  --nn1 bin_source/NN_trainer/v4/models/W64-B2-v4.split.fp16.onnx \
  --d4 --out bin_source/NN_trainer/v4/runs/single_d4.json
```

### 4. 评分 (`evaluate`)

`--policy` 和 `--against` 均接受单网 `.onnx` 或合成策略 `.json`。单策略评分还可用 `--policy w64.f32`，按文件扩展名自动选择 CPU，参数 `--backend` 只接受 `cuda` 或 `trt`，传入 `cpu` 会报错。原生程序仍须链接 ONNX Runtime、CUDA 运行库和 zlib。新盘模式现场用系统真随机生成高潜盘；回放模式按报告内保存的真实 `gameSeed` 原序重打：

```bash
# 同盘配对闭环评测（10,000 盘新盘）
bin_source/NN_trainer/nn_trainer evaluate \
  --policy bin_source/NN_trainer/v4/runs/blend.json \
  --against bin_source/NN_trainer/v4/models/W64-B2-v4.split.fp16.onnx \
  --games 10000 --backend trt \
  --out bin_source/NN_trainer/v4/runs/eval_10k.json

# 按旧报告真实种子同盘复跑
bin_source/NN_trainer/nn_trainer evaluate \
  --policy bin_source/NN_trainer/v4/runs/candidate.onnx \
  --replay-from bin_source/NN_trainer/v4/runs/eval_10k.json \
  --backend trt
```

### 5. 蒸馏 (`distill`)

通过 `distill.sh` 一键完成“C++ 教师自对弈写无压缩紧凑临时样本 → Python GPU 还原并蒸馏训练 → 自动导出校验 ONNX → 删除临时样本”。支持指定 `--warm-start`、`--per-game`（每盘最多保留的决策点数，默认 `2`；全状态保留可设较大数如 `999`）及学生网络规模与训练超参：

```bash
bash code/tools/NN_trainer/distill.sh \
  --teacher bin_source/NN_trainer/v4/runs/blend.json \
  --games 24000 --val-games 1500 --per-game 999 \
  --warm-start bin_source/NN_trainer/v4/models/W64-B2-v4.pt \
  --width 64 --blocks 2 --epochs 24 --lr 1e-3 \
  --backend trt \
  --out-dir bin_source/NN_trainer/v5/models \
  --name W64-B2-v5
```

## 固定约定与产物说明

- **对局规则**：全局固定 16×16、40 雷，仅安全打开首格 `(0,0)`，严格筛选高潜盘（`3BV/DOM > 160%`），第 2 步起完全由策略自主决策。
- **独立真随机种子**：采样、评分与蒸馏的新盘均由系统真随机现场生成 128 位种子，不使用固定种子池或全局排除列表；复现仅依赖分片或评测报告内保存的真实 `gameSeed`。
- **采样细节**：主轨迹每步固定 10% 概率抽样（`MoveProof`、唯一可存活招及 `MicroThrP` 已解残局直接执行，不抽样也不进 CRN）；相容摆法数 `< 8192` 时全量枚举洗牌并按需筛 160%，否则拒采；40,000 次 CRN 续打完成后乱序凑满 64 条压缩落盘，调度派发 GPU 时优先推进最老在途根控内存。
- **防脏读产物发布**：`train.py` 与 `distill.py` 仅在本次验证集产出有限最佳 epoch 权重且配套 FP16 分头 ONNX 图与数值校验通过后，以同一时间戳原子发布 `<name>_<YYYYMMDD_HHMMSS>.pt` 与 `<name>_<YYYYMMDD_HHMMSS>.onnx`，绝不覆写旧文件；校验失败或无有效权重时不写盘并返回非零退出码。
- **资产存放**：所有 `.pt`、`.onnx`、`.bin`、`.json`、可执行文件等二进制与数据资产统一放在 `.gitignore` 忽略的 `bin_source/NN_trainer/`，不放进 `code/`。

## 桌面与 WebAssembly 权重

在仓库根目录执行以下命令。归档根目录须包含 `physics.pt` 和相同训练所用的 `calib.json`。

```sh
python code/tools/NN_trainer/train/export_cpp.py w96-144280206.pt code/ui/web/network.bin --archive w96-results.zip
```

`network.bin` 仅用于标准中级（16×16、40 雷），当前为 3,019,580 字节。36 字节的小端文件头依次写入 8 字节标识 `MSSNN03\0`、六个 uint32（主网宽度、块数、条件标志、两段权重各自的元素数、校准节点数）和一个 FP32 效率偏置。随后是 FP32 校准表、17 组效率右端点与对数斜率，以及折叠批归一化后的两段 FP16 权重（W96-B4 条件策略和 W32-B2 估分网）。引擎载入时展开为 FP32。若改用相同输入、FiLM 结构及斜率范围的 W64-B2 条件策略，随权重一起更新校准表即可。

### 离线单网工具（独立文件）

先确保输出目录 `bin_source/NN_trainer/` 已存在。在仓库根目录使用 PyTorch 和 NumPy 导出 W64-B2 检查点。导出器折叠批归一化参数，写入 357,314 个小端 FP32，无文件头。

```sh
python code/tools/NN_trainer/train/export_cpp.py checkpoint.pt bin_source/NN_trainer/w64.f32
```
