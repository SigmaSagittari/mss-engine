# mss 0.18

[中文](README_zh.md)

Minesweeper for play, position analysis, board editing and replay review. The local HTTP server and the WebAssembly worker use the same C++20 engine. Select efficiency or win rate in the toolbar.

Live Web App (WebAssembly): [https://sigmasagittari.github.io/mss-engine/](https://sigmasagittari.github.io/mss-engine/)

## Run

On Windows, run `build.bat` with PowerShell and MinGW-w64 installed under `D:/codeenvset/mingw64`. Use `build.bat --build-only` to compile without launching. Run `build-mingw/mss018.exe` from the repository root so it can serve `code/ui/web/` and load its 16×16 model.

For static hosting, activate Emscripten, run `python code/ui/build_wasm.py` and serve `code/ui/web/` over HTTP. An optional positional directory redirects the generated JS and WASM. For releases only, `--publish` builds a complete site and pushes to origin/gh-pages. Review local changes before using `publish.bat`, which also commits changes and pushes main.

## Tools

Build these separately from the application. Use `g++ -std=c++20 -O2 -Wall -Wextra -Icode` and link engine sources from code/core, code/game and code/algo.

- **fifty_fifty_catalog** takes patterns.csv and an output header path. Compare the generated catalog with the engine header before replacing it.
- **NN_trainer** provides sampling, evaluation, distillation and Python training. Use build.sh with ORT_DIR pointing to ONNX Runtime GPU. Single-policy evaluation accepts raw .f32 on CPU. The inference binaries still link ONNX Runtime, CUDA runtime and zlib. Match runtime DLLs to the headers.
- **NN_replay_export** produces HTML from `--policy w64.f32 --board FILE --out replay.html`. Link the same inference libraries and NN_trainer's infer_reservoir.cpp, game_play.cpp, parallel_game_runner.cpp and composer.cpp.
- **DOMSampler** uses sample-roots followed by sample-dom. The CPU-only build (`build.sh --cpu`) processes existing roots without neural inference.
- **ZNT_Sampler** includes its own splitting implementation. Use run.bat on Windows. Run the sampler from a dedicated output directory.

Export a W64 checkpoint with PyTorch and NumPy. The web model is exactly 357,314 little-endian floats with folded batch normalization and no header.

```sh
python code/tools/NN_trainer/train/export_cpp.py checkpoint.pt w64.f32
```

[MIT license](LICENSE)
