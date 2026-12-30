# 文档索引

## 使用与部署

[中文使用说明](../README_zh.md) · [English](../README.md) · [MIT 许可证](../LICENSE)

## 开发规范

| 文件 | 职责 |
| --- | --- |
| [AGENTS.md](../AGENTS.md) | 范围、优先级、冲突处理、读取清单与授权 |
| [review.md](prompts/review.md) | 开发、审查、调查疑点与交付核验 |
| [style.md](prompts/style.md) | C++ 语法、声明和诊断的硬规则 |
| [design.md](prompts/design.md) | 接口、职责、错误语义和可读性的软规则 |
| [storage.md](prompts/storage.md) | 初始化、所有权、模块存储与生命周期 |
| [performance.md](prompts/performance.md) | 数据结构、热路径、协作取消与性能比较 |
| [ui.md](prompts/ui.md) | 浏览器交互、零闪屏、请求链路与长任务 |
| [test.md](prompts/test.md) | 真实盘面、正确性依据、回归与测试组织 |
| [operations.md](prompts/operations.md) | 构建、运行、超时、临时目录与下载 |
| [writing.md](prompts/writing.md) | 回复、数据表格与代码注释 |

## 工具说明

- [export_cpp.py](../code/tools/export_cpp.py) · 将训练好的 `.pt` 权重导出为桌面与 Wasm 共用的 `code/ui/web/network.bin`
- `code/tools/fifty_fifty_catalog/` · 生成内置 50-50 模板目录

## 研究报告

[ThrP 神经网络模型演进报告](report/thrp-model-evolution.md)

探索性实验记录统一归口到仓库外 `experiments/MEMORY.md`。

## 日志与待办

- [工具链日志](log/README.md) · 编译器与平台问题
- [待办](TODO.md) · 后续目标
