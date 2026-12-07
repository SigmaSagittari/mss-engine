# 文档索引

仓库总入口是 `AGENTS.md`，作用域、优先级、读取清单与授权规则均在该文件中维护。本页仅说明各文档的职责归属。

| 主题 | 归属文档 |
| --- | --- |
| 作用域、优先级、读取清单、授权、分支与提交 | [`AGENTS.md`](../AGENTS.md) |
| 工作方法、审查流程、可靠性判断、重构交付审计 | [`prompts/review.md`](prompts/review.md) |
| C++ 硬规则：语法、初始化、内存与视图、回调、模块存储机制 | [`prompts/style.md`](prompts/style.md) |
| C++ 软规则：最小接口、调用边界、头文件组织、命名空间、可读性与注释 | [`prompts/design.md`](prompts/design.md) |
| 实现中的诊断终止、性能、领域职责、UI / JS 边界 | [`prompts/implementation.md`](prompts/implementation.md) |
| 测试数据源、正确性判定、回归组织与真实盘面定义 | [`prompts/test.md`](prompts/test.md) |
| 构建入口、临时目录、运行、硬超时、benchmark、下载与代理 | [`prompts/operations.md`](prompts/operations.md) |
| 回复表达、表格规范与面向读者的注释写法 | [`prompts/writing.md`](prompts/writing.md) |
| 用户已拍板的长期设计决策与禁止事项（反悔即删） | [`MEMORY.md`](MEMORY.md) |
| 待办事项 | [`TODO.md`](TODO.md) |
| 外部工具链与环境踩坑日志 | [`log/README.md`](log/README.md) |

## 维护约定

- 每条规则只写在归属文档中，其他文档只作引用；若引用与归属文档冲突，以归属文档为准并同步修正引用。
- 规则文档不记录模块当前的落地进度，模块状态以源码目录为准。
- 调整规则或文件名后，同步核对本页归属表及各文档内的交叉引用。
