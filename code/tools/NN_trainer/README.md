# ThrP 神经网络工具

## 构建

原生工具使用 GCC、zlib 和 ONNX Runtime GPU。将 `ORT_DIR` 指向含 `include/` 和 `lib/` 的 ONNX Runtime GPU 目录。Windows 从 `lib/onnxruntime.dll` 链接，Linux 从 `lib/libonnxruntime.so` 链接。若链接器的默认搜索路径中没有 CUDA 运行库，用 `CUDART_LIB` 指定匹配的运行库文件。

```bash
ORT_DIR=/path/to/onnxruntime-gpu CUDART_LIB=/path/to/cudart bash code/tools/NN_trainer/build.sh
```

产物为 `bin_source/NN_trainer/nn_trainer`，Windows 产物带 `.exe`。Windows 使用 Git Bash 和 MinGW 时，将编译器所配的 MinGW DLL、ONNX Runtime GPU 和 CUDA 运行库目录放在 `PATH` 前部。Linux 的动态库搜索路径须能找到匹配的 CUDA 和 cuDNN。使用 TensorRT 后端时还需匹配的 TensorRT 动态库。

训练和蒸馏环境需安装支持 CUDA 的 PyTorch、NumPy、ONNX 和 ONNX Runtime。蒸馏脚本可用 `PYTHON` 指定这个环境的 Python。

## 五个算子

在仓库根目录执行。`model` 和 `second` 指向实际存在的 FP16 分头 ONNX 文件。Windows 将 `trainer` 设为带 `.exe` 的路径。

```bash
assets=bin_source/NN_trainer
tools=code/tools/NN_trainer
trainer="$assets/nn_trainer"
model="$assets/model.onnx"
second="$assets/second.onnx"

# 采样。续跑使用同一个目录，目标是该目录的累计样本数。
"$trainer" sample --model "$model" --out-dir "$assets/samples" --target-samples 64

# 评分。可用 --against 指定同盘配对的第二个策略。
"$trainer" evaluate --policy "$model" --against "$second" --games 200 --out "$assets/report.json"
"$trainer" evaluate --policy "$model" --replay-from "$assets/report.json"

# 合成。省略 --nn2 时可为单网启用 D4。
"$trainer" compose --nn1 "$model" --nn2 "$second" --alpha 0.5 --tau 0 --d4 --out "$assets/policy.json"

# 蒸馏。教师也可直接使用单网 ONNX。
bash "$tools/distill.sh" --teacher "$assets/policy.json" --games 1000 --val-games 200 \
  --out-dir "$assets/models" --name student

# 训练。支持 --objective exp 或 ceff，可用 --warm-start 指定初始 .pt。
python "$tools/train/train.py" --shards "$assets/samples" --objective exp --out-dir "$assets/models" --name single
```

采样、评分和蒸馏默认使用 CUDA 后端、高潜盘（`3BV/DOM > 160%`）与固定首格 `(0,0)`。用 `--backend trt` 切换到 TensorRT。报告回放直接使用报告里的真实 `gameSeed`。

训练与蒸馏各自输出一对经过校验的 `<name>_<YYYYMMDD_HHMMSS>.pt` 和 `<name>_<YYYYMMDD_HHMMSS>.onnx`。
