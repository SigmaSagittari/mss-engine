# DOMSampler

从真实驾驶员对局采集公开根，再用独立自然采样标注相容雷图。固定中级 16×16、40 雷、首格 `(0,0)` 安全。

## 环境与构建

在仓库根目录执行。完整构建与 NN_trainer 共用 ONNX Runtime GPU 和 CUDA 运行库。默认输出到 `bin_source/DOMSampler/dom_sampler`，Windows 附加 `.exe`。

已有根局面时可直接使用下方 `--cpu` 构建，跳过神经网络采集。

## 快速开始

```bash
ORT_DIR=/path/to/onnxruntime-gpu CUDART_LIB=/path/to/libcudart.so.12 bash code/tools/DOMSampler/build.sh
bin_source/DOMSampler/dom_sampler sample-roots --model /path/to/driver.onnx --target-roots 10000 \
  --out bin_source/DOMSampler/roots.bin

bash code/tools/DOMSampler/build.sh --cpu
bin_source/DOMSampler/dom_sampler sample-dom --roots bin_source/DOMSampler/roots.bin \
  --out-dir bin_source/DOMSampler/corpus --workers 15
```

## 采样参数与续跑

`sample-roots` 在严格 `3BV/DOM > 160%` 的新盘上用单网走棋。驾驶员正常打完每局，保留模型决策点中原始相容图数至少 8192 的局面。每次遇到合格局面时，以合格局面累计数的倒数更新该局保留项，保证最终等概率选中其中一个。没有合格局面的对局跳过。选中后用驾驶员所处的自然高潜母图给前缀赋值，从加完后相容图数仍至少 8192 的长度里等概率抽取 k，包含 k=0。可用 `--backend cuda|trt`、`--device N`、`--batch-size N`、`--reservoir N` 和 `--trt-cache DIR` 配置 GPU。续跑使用原模型，`--target-roots` 是累计目标。

`sample-dom` 由母图和已揭格恢复公开数字，重建固定 Order，再将前 k 格标为 Forced Mine 或 Forced Safe，然后计算相容图数。Forced Safe 的数字仍未知。Forced 状态不计为操作，实旗只保留驾驶员操作状态，前缀以外的隐藏雷位不提供约束。以 `--draws N` 指定单根预算，默认 40,000。相容图数 C 小于 8192 的根走精确枚举，可作为验证根。其余根在 C 不超过 N 时全枚举，在 C 大于 N 时独立有放回抽 N 张。两种模式都对每张图求精确空盘 DOM 和 3BV，保留完整 ZNT 分布。用原参数重跑可跳过已经发布并校验的根。

## 固定展开顺序

Order 以初始已揭数字格，以及由公开数字和总雷数确定的所有必雷、必安为起点。除 Basic 推导外，还检查全局雷概率。概率端点需要确认反向赋值无解，避免把极小的另一种可能性当成确定。其余格按到最近起点的曼哈顿距离升序排列。同距按行优先格号排列。整个生成过程使用同一顺序。玩家实旗不提供初始事实，未被证明的插旗格仍参与排序。采集与回放共用 `condition.h` 和 `order.h`，后续 Train 和 Generate 可直接复用。

## 文件格式

整数和 64 位 bitboard 块按小端存放。格号为 `row * 16 + col`，格 0 对应第一块的最低位。所有根的序号从 0 开始。

- `roots.bin` 以 9 字节文件头开头，前 8 字节为 `DOMROOT4`，末字节 0 表示整个文件使用自然高潜母图。每条 97 字节，依次为 mines、flags、revealed（各 32 字节）和 1 字节的 k。
- `roots.bin.games` 前 24 字节依次为 `DOMGAME2`、16 字节模型摘要（低字在前）。之后每根一个 16 字节源对局 ID，低字在前。用它按对局划分训练和验证。
- `corpus/root-XXXXXXXX.bin` 每个根一个文件，名称为十进制序号。文件头 96 字节，依次为 `DOMDATA1`、根记录摘要、随机流种子、雷图序列摘要、标签摘要（四项均为 16 字节，低字在前）、8 字节 IEEE 754 相容图计数、4 个 32 位整数（样本数、模式、枚举上限、MC 张数）。模式 0 为枚举，1 为 MC。小根的计数精确，大根以 binary64 近似保存。文件头后按布局生成顺序保存 `(DOM, 3BV)` 字节对。
- 先写 `.part` 并同步，再发布正式真值文件。每个输出使用进程锁，退出会释放锁。根记录续跑时仅恢复完整的 97 字节记录及对应的源对局 ID。

## 迁移已有根

先停止旧文件的写入，再转换到新路径。

```bash
python code/tools/DOMSampler/migrate_roots.py /path/to/old-roots.bin /path/to/roots.bin
```

脚本接受旧 96 字节根和全部为 k=0 的 `DOMROOT2` 或 `DOMROOT3` 文件，按原顺序转换并原样复制旧对局 ID 文件。旧 ID 文件使用 `DOMGAME1` 格式（32 字节头后为逐根 ID）。迁移保留旧样本的对局归属；一局一根采集使用新文件。旧文件保留。旧非零前缀按旧 Order 定义，转换器会拒绝含此类根的输入。k=0 的旧真值可通过原采样参数和随机流回放。如果历史枚举门槛与当前预算规则不同，原目录仍可回放，新采集需使用新目录。非零前缀的根摘要含 Order 版本和 k。

## 复原雷位

```bash
bin_source/DOMSampler/dom_sampler sample-dom --roots bin_source/DOMSampler/roots.bin \
  --out-dir bin_source/DOMSampler/corpus --root-index 0 --layouts /path/to/root-0.layouts
```

输出每张图 32 字节，按标签顺序排列。枚举和 MC 均按根中保存的 k 恢复原条件。枚举使用固定遍历顺序，MC 用已保存的 U128 随机种子调用现有条件抽样器。回放不重新求 DOM，先校验标签摘要，再核对完整雷图序列摘要，通过后才发布雷图文件。复原依赖 `DOMDATA1` 对应的概率引擎版本与浮点语义，采集时应保留构建所用的源码版本。更换机器前用同一根验证雷图摘要。


## 训练数据边界

第一代采集全部使用驾驶员的自然高潜母图。生成的雷图、模型概率和生成权重不作为训练标签。Train 从已有分片复原雷位并直接使用已有 DOM / 3BV 标签。实际生成评估的产物单独保存。

## 训练和独立测试

解压采样归档，使目录下含有 roots.bin、roots.bin.games 和 corpus。先用同版 CPU 采样器构建软标签缓存，再用 PyTorch 训练。以下命令从仓库根目录运行，DATA、RUN 分别为输入和输出目录。

    bin_source/DOMSampler/dom_sampler train-cache --roots DATA/roots.bin --out-dir DATA/corpus --cache RUN/soft-labels.bin --workers 12
    python code/tools/DOMSampler/train.py train --cache RUN/soft-labels.bin --dataset DATA --out RUN
    python code/tools/DOMSampler/train.py train --cache RUN/soft-labels.bin --dataset DATA --out RUN --max-supervised 195
    python code/tools/DOMSampler/train.py evaluate --cache RUN/soft-labels.bin --dataset DATA --out RUN
    python code/tools/DOMSampler/train.py generate-test --cache RUN/soft-labels.bin --dataset DATA --out RUN --native bin_source/DOMSampler/dom_sampler --replays TEMP

训练按源对局 ID 和母图雷位分组固定 80/10/10 划分。选 checkpoint 时只读取验证集成绩。输入包括公开数字、Forced 状态、实旗、自然雷概率、下一格和盘面汇总量。母图剩余雷位与母图分数不进入网络。母图分组统计从 RUN/mother-scores.csv 读取已有精确分数，新建缓存不会解算母图。

分布头学习单调的连续 ZNT 尾概率，训练门槛间隔五个百分点。雷概率头在现有自然雷率的对数赔率上学习随门槛变化的修正。同根零命中时，尾概率仍有监督，下一格条件雷率不计入损失。195% 截断实验的训练和验证均只使用 195% 及以下的门槛。

生成测试使用固定 Order。组合计数保证每个取值相容，少于 8192 张相容图时完整枚举剩余布局。在已选测试根的自然回放中找到相同雷图时复用已有标签。每步和末端保留 3% 自然混合，记录实际分支和末端概率，用于计算整图提议概率、重要性权重和有效样本量。
