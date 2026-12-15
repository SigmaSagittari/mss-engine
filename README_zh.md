# mss 0.18

[English](README.md)

支持游玩、盘面分析、布雷编辑与逐手复盘。顶栏可切换效率和胜率环境。本地 HTTP 服务和 WebAssembly Worker 共用 C++20 引擎。

在线网页版（WebAssembly）：[https://sigmasagittari.github.io/mss-engine/](https://sigmasagittari.github.io/mss-engine/)

## 运行

Windows 下使用 PowerShell 和安装在 `D:/codeenvset/mingw64` 的 MinGW-w64。双击 `build.bat` 编译并启动。仅编译用 `build.bat --build-only`。从仓库根目录运行 `build-mingw/mss018.exe`，以便读取 `code/ui/web/` 及其中的 16×16 模型。

静态部署时先激活 Emscripten，运行 `python code/ui/build_wasm.py`，再用 HTTP 服务托管 `code/ui/web/`。传入目录参数可单独指定 JS 和 WASM 的输出位置。发布专用参数 `--publish` 会构建完整站点并推送至 origin/gh-pages。`publish.bat` 还会提交改动并推送 main，使用前请检查工作区。

## 工具

各工具与主程序分开构建。使用 `g++ -std=c++20 -O2 -Wall -Wextra -Icode`，链接 code/core、code/game 和 code/algo 下的引擎源码。

- **fifty_fifty_catalog** 接收 patterns.csv 和输出头文件路径。建议先生成到临时目录，与引擎内的模板目录比对。
- **NN_trainer** 提供采样、评估、蒸馏和 Python 训练脚本。运行 build.sh 前将 ORT_DIR 指向 ONNX Runtime GPU。单策略评估支持 CPU 直接读取 .f32。推理工具仍需链接 ONNX Runtime、CUDA 运行库和 zlib，运行时 DLL 版本需与头文件匹配。
- **NN_replay_export** 用 `--policy w64.f32 --board FILE --out replay.html` 导出回放。链接上述推理库及 NN_trainer 下的 infer_reservoir.cpp、game_play.cpp、parallel_game_runner.cpp 和 composer.cpp。
- **DOMSampler** 先用 sample-roots 生成根局面，再运行 sample-dom。已有根局面可用 `build.sh --cpu` 构建无需网络推理的版本。
- **ZNT_Sampler** 自带分裂采样实现。Windows 可用 run.bat，单独启动采样器时请在专用输出目录运行。

使用 PyTorch 和 NumPy 导出 W64 检查点。网页模型折叠批归一化参数，输出严格为 357,314 个小端 FP32，无文件头。

```sh
python code/tools/NN_trainer/train/export_cpp.py checkpoint.pt w64.f32
```

[MIT 许可证](LICENSE)
