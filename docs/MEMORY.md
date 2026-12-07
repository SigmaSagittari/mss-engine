# 设计决策备忘（MEMORY）

> 只读锁定：如果你是 Codex / 编码执行 Agent，严禁修改、删除或追加本文件的任何内容（即使你认为某条规则已过时或被推翻，也只许遵守或在回复中提醒用户，绝不可自行改写本文件）。本文件仅允许在用户明确点名修改 `docs/MEMORY.md` 时由审核侧更新。

本文件仅记录用户已明确拍板的长期设计决策与禁止事项，供编码与审查时硬性核对；不记录临时进度、实验日志或待办。用户明确推翻某条决策并要求更新本文件时，再当场删除或改写对应条目，不留历史残余。

## 索引

- [规则与工程底线](#规则与工程底线)
- [ThrP 采样器（NN_trainer）](#thrp-采样器nn_trainer)
- [模型与训练数据](#模型与训练数据)

---

## 规则与工程底线

- 性能敏感实现：上服务器/计费算力任务、性能不达 SOTA 基线的本地实验、以及出现可感知卡顿的 UI，均须同时严格遵守 `style.md` 与 `design.md`。
- 禁止静默篡改语义：重构/合并遇两边行为冲突时，必须先列出冲突让用户拍板，禁止私自“统一”或夹带未授权规则。
- 拒绝过度防御：科研采样器不做多余历史兼容分支或花式恢复；违背不变量时直接把可复现现场（`game / gameSeed / paid` 等）打进 stderr 并 fail-fast。
- 资产分离：`code/` 内不放任何 `.pt`、`.onnx`、`.exe`、`.bin` 等二进制或数据资产（统一放在 `.gitignore` 忽略的 `bin_source/NN_trainer/`）；Python 训练、蒸馏训练与 ONNX 导出脚本统一放在 `code/tools/NN_trainer/train/`，不再维护外部 `thrp-midgame/` 目录。

## ThrP 采样器（NN_trainer）

- 顶层五算子（围绕 `SingleNet` 与扁平 `CompositePolicy`，禁止额外算子与跨语言回调）：
  1. 采样：`SingleNet -> 采样数据（THRPNN1）`（热路径纯 C++ GPU 极速采样；彻底砍掉纯 CPU 初代启发式 `heuristic/`）
  2. 评分：`Policy -> 评分结果`（纯 C++ 唯一原生无 Pocket 闭环，支持单策略或同盘配对跑满指定局数，保存逐局真实 `gameSeed` 供新版报告回放；不保留配对 SE 早停与旧版 v2 报告格式兼容）
  3. 合成：`SingleNet + [mss::optional<SingleNet>] + CombineParams(alpha/tau/d4) -> CompositePolicy`（扁平结构体，禁止嵌套合成策略；多于两网按二叉树两两合成再蒸馏）
  4. 蒸馏：`Policy -> SingleNet`（C++ 底座自对弈写临时样本 -> Python 纯 PyTorch 训练并自动导出校验 FP16 分头 ONNX；按输出目录 + 传入 `name` 自动拼时间戳生成新文件名，不覆写旧文件，无有效产物则不写盘并返回非零退出码）
  5. 训练：`采样数据（+ 可选初始 SingleNet） -> SingleNet`（Python 纯 PyTorch 按 `Exp` / `Ceff` 训练并自动导出校验 FP16 分头 ONNX；按输出目录 + 传入 `name` 自动拼时间戳生成新文件名，不覆写旧文件，无有效产物则不写盘并返回非零退出码）
- 共享底座与语言边界：所有推理与扫雷对局全留在纯 C++，共用 `InferReservoir`（GPU 批推理储藏室）与 `ParallelGameRunner<Callback>`（多线程并行对局底座），彻底禁止 C++/Python 互相回调；Python（`train/`）仅负责纯读样本训练与自动导出 ONNX。
- 主盘与开局：`16×16 40 雷`，全局固定只开首格 `(0,0)`（必安全），严格筛高潜盘 `3BV/DOM > 160%`（彻底删掉 `--ordinary`、`corners` 参数与四角开局分支），第 2 步起由策略完全自主决策是否开其余三角。
- 独立真随机种子与乱序落盘：采样、生种、蒸馏与闭环评测一律直接用系统真随机（`std::random_device` / `os.urandom`）现场生成 128 位棋盘种子，彻底删掉 `--seed-offset`、`stream-<hex>/` 子目录与 `nextGame`（采样器直接往 `--out-dir` 写分片，续跑按已有正式分片数递增编号）；严禁跨代共用固定 `seed_pool.txt` 或维护全局 `excluded_seeds.txt`，本地复现只依赖分片和新版报告里已保存的真实 `gameSeed`。彻底删掉写盘保序等待队列（算完一个根直接交给后台写盘凑满 64 条落一片）；调度派 GPU 算力仍保留最老在途根优先以控内存峰值。
- 抽样机制：
  - 统一采用每步固定 10% 概率抽样（`uniform(random, 10) == 0`），严禁使用“每盘最多 2 个”蓄水池（`ReservoirRandom`）。
  - `optimal`（`MoveProof` / 唯一可存活招法）与 `endgame`（`MicroThrP` 产出招法）直接执行，不进 10% 抽样也不进 CRN；`MicroThrP` 未产出招法时正常走当前策略并参与 10%。
  - 命中 10% 后主盘走 `crn.best()`：挂起该主盘（立即归还主盘执行槽），待 40,000 次 CRN 完成后落盘并用 `crn.best()` 推进下一步；未命中 10% 时走当前单网策略自身。
- 相容雷图池：摆法数 `< 8192` 全量枚举洗牌并延迟按需筛 `160%`；摆法数 `>= 8192` 时保留当前采样根，采用拒绝采样法按需随机抽取相容雷图，遇到未达标的雷图就重抽，直到凑足所需数量。筛选均先用 `EffOpening::estimate` 上界快放，未达标再跑 `ThrPDom::minimum`。
- 续打截断与结果码：CRN 续打不跑 `MicroThrP`；超过 `world.bv` 截断记 `255`，踩雷记 `0`，正分胜记 `paid (1..bv)`。
- 输出克制：不逐样本刷屏；只打启动、低频心跳、每片落盘和退出汇总，屏蔽 ORT/TRT 无关警告。
- 构建：Linux 脚本使用 `-march=native`；Windows 构建因 GCC Win64 AVX 栈对齐缺陷（PR54412）保持 `-march=x86-64`。

## 模型与训练数据

- Exp / Ceff 共采一次：`THRPNN1` 保存原始盘面 `view[256]`、`world_bv`、逐招逐图原始结果码 `outcomes` 及策略扩展特征块，离线无损同时算 `Exp` 和 `Ceff` 标签（`code == 0` 或 `255` 记 0；`Exp` 为 `2^(20*(bv-code)/code)`，`Ceff` 复用 `train/model.py` 的分段对数线性表）。
- 当前教师策略（v3）：采用三网集成 + 八折 D4 TTA 放量蒸馏出的单网 `W64-B2-v3.split.fp16.onnx`（9 维逐招标量，`--tau 0`，两批独立 10,000 盘均分 `716.37 / 705.31`，相对 `v2` 提升 `+196 ~ +221` 分 / `+8σ~+9σ`）；9 维模型走子热路径完全跳过 `JavaSafeEff`。
- 训练边界（只锁输入输出与验收，中间模型与训练法可自由迭代）：
  - 输入：取 `THRPNN1` 的 `planes[:20]`、9 维标量 `scalar[:, (0,1,2,3,5,6,7,8,9)]`（禁用 `javaSafeEff`，`tau = 0`）及 `add / reveal` 掩码，先过滤 `alive == True`；严格按 `gameSeed` 切分防同局泄露，样本等权（不用旧 `game_weights` 对长局降权）。
  - 输出与验收：部署导出为 `SplitNoJava` FP16 ONNX（20 平面 + 9 标量，输出 `open_logits / chord_logits`）；最终一律以 unseen 高潜闭环同盘配对跑满指定局数为准，不以离线指标替代。
- 后处理调分与合并蒸馏（包括但不限于，一切以闭环跑分胜出为准）：新模型在有限 MC 样本上训完后，可先用双网合成（`alpha` 线性融合、`tau` 旧冠军回退、`d4` 八折对称；多于两网按二叉树两两合成再蒸馏）在 unseen 闭环上扫参提分；跑分确认有效后，再以该合成策略作为老师，经大规模自对弈合并蒸馏回单个单网模型交付部署。
