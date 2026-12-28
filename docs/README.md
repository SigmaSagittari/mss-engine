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

- [NN_trainer](../code/tools/NN_trainer/README.md) · 策略采样、训练、合成、评估、蒸馏和导出
- [DOMSampler](../code/tools/DOMSampler/README.md) · 公开根局面、条件分布、回放和训练
- [ZNT_Sampler](../code/tools/ZNT_Sampler/README.md) · 中级与高级空盘的分裂采样、权重和输出格式

## 研究报告

- [ThrP `anchor v2` 条件策略与自动激进度](report/2026-12-28-anchor-v2-w96-slope-model.md) · W96-B4、W32-B2 与 30 万盘独立终测
- [ThrP `anchor v1` 单图多首招训练与评测](report/2026-12-27-anchor-v1-single-board-exp.md) · 新底座信任域锚定训练与 30 万盘独立终测
- [ThrP 历代模型与 v5 定版](report/2026-12-09-thrp-model-training-and-evaluation.md) · `tau` 系列训练与独立评测记录
- [DOMSampler 分裂采样与自然概率估计](report/DOMSampler-Splitting.md) · 四分裂推导和历史实验
- [逐行前缀的 ZNT 分布与训练方案](report/DOMSampler-PrefixSplitting.md) · 研究方案及待验证问题

## 研究备忘、日志与待办

- [研究备忘](memory.md) · DOM 打法输入和已放弃的路线
- [工具链日志](log/README.md) · 编译器与平台问题
- [待办](TODO.md) · 后续目标
