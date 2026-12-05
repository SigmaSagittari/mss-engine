# ThrP 采样器

两个策略共用同一套 C++ 采集、分片校验和续跑。构建依赖 GCC 11.4+ 和 zlib 开发包。v2 另需 ONNX Runtime GPU 的 C++ 解压目录，以及匹配的 CUDA、cuDNN 和 TensorRT 动态库。构建结果位于仓库根目录的 build-linux 下。

从 v1 目录构建和启动 CPU 策略。

```bash
bash build_sampler_v1.sh
../../../../build-linux/sampler_v1 --workers 16 --roots 256 --rollouts 40000 \
  --seed-offset 1 --max-samples 20000 --excluded ../common/excluded_seeds.txt --out-dir collection
```

从 v2 目录构建和启动 W48-B2。

```bash
bash build_sampler_v2.sh --ort-dir ./onnxruntime-linux-x64-gpu
nohup bash run_collect.sh --ort-dir ./onnxruntime-linux-x64-gpu --backend trt --fp16 --device cuda:0 \
  --workers 20 --batch-size 256 --model frozen/W48-B2.split.fp16.onnx --tau 2.0 --roots 512 \
  --rollouts 40000 --seed-offset 1 --max-samples 20000 \
  --out-dir collection > collect.log 2>&1 &
```

排除清单共用 `common/excluded_seeds.txt`。直接启动采样器时，通过 `--excluded FILE` 传入清单。v2 启动脚本默认使用这份共享清单，可用同一选项覆盖。

CUDA 库目录可通过 CUDA_LIB_DIRS 指定，链接时的运行库可通过 CUDART_LIB 指定，TensorRT 库目录可通过 TRT_LIB_DIR 指定。首次运行构建 TensorRT 引擎，后续从 --trt-cache 读取。v2 推理张量使用 20 个平面和 10 个逐招标量。

两代默认筛选 DOM 严格大于 160% 的源盘与相容雷图，--ordinary 可关闭此筛选。每盘按四角顺序开局，在策略允许采样的决策上用蓄水池保留至多两个根。--roots 默认 256，--rollouts 默认 40000。合法摆法小于 --enumeration-limit 时全量枚举并洗牌，默认门槛 8192，传 0 使用蒙特卡洛。每张蒙特卡洛雷图按种子、已付点击和图编号独立派生。统计按根顺序提交，未写入的预抽雷图可以重建。

v1 用 JavaSafeEff 和 WinRate，只有 WinRate 决策参与蓄水池。v2 的主轨迹可启用 MicroThrP，续打跳过 MicroThrP，只有 NN 决策参与主轨迹蓄水池。v2 的完整训练特征在根准备阶段补齐，包含 24 个平面和 14 个逐招标量。

每片最多 64 个根。SIGINT 或 SIGTERM 刷出已完成的连续前缀。沿用原输出目录、种子偏移和签名配置即可续跑，--max-samples 是累计目标。游标记录实际招法和旗位变化。统一格式的种子流使用新游标，旧种子流可继续用旧版本采集器。

两个二进制均接受 --verify-shards FILE_OR_DIR，离线解压并校验 CRC32、记录边界和 CRN 计数。支持 THRPNN1 和旧 THRPV2B/C/D。THRPNN1 存盘面、招法、逐图 3BV 和逐招结果，再附有长度前缀的策略特征块。结果码 0 表示负，1 至 216 表示正分胜局的点击数，255 表示零分胜局或截断。Python 训练、读取和模型导出都位于仓库外的 thrp-midgame。

