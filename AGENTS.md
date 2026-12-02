# 仓库 Agent 入口

本仓库只维护 `code/`。`docs/TODO.md` 及源码旧注释里的草案、快照和待办，均不构成当前工作的授权或规范。

本项目是 C 风格的 C++ 高性能计算库，追求精简、直接与性能优先，不为语言特性增加抽象、包装、胶水层或重复状态。

## 规则优先级

发生冲突时按以下顺序裁定，靠前者优先：

1. 用户当前明确要求。
2. 本文件的作用域与授权规则。
3. `docs/prompts/review.md`。
4. 任务对应的子文档（`style.md`、`design.md`、`implementation.md`、`test.md`、`operations.md`、`writing.md`）。
5. 现有代码与相邻实现（仅作风格与 API 事实依据，不构成授权）。
6. 架构草案、待办、旧注释或历史批准（不构成当前授权）。

文档之间存在冲突时，先指出冲突并向用户确认，不得自行择一执行。每条规则只在归属文档中写明，其他文档仅作引用；归属清单见 `docs/README.md`。

## 任务读取清单

按任务类型完整读取对应文档，不要加载无关文档，也不要将大段无关源码灌入上下文：

| 任务类型 | 需读取的文档 |
| --- | --- |
| 写代码或审查代码 | `docs/prompts/review.md`、`docs/prompts/writing.md`（若适用） |
| 涉及 C++ 实现 | 再加 `docs/prompts/style.md` |
| 重构、整理头文件、接口或风格审查 | 再加 `docs/prompts/design.md` |
| 修改实现代码 | 再加 `docs/prompts/implementation.md` |
| 新增或修改测试 | 再加 `docs/prompts/implementation.md` 与 `docs/prompts/test.md` |
| 运行程序、测试、benchmark 或下载工具 | 再加 `docs/prompts/operations.md` |

## 授权与范围

只修改完成任务所需的最小文件集，保留用户已有修改。临时文件与临时目录的使用和清理规则见 `docs/prompts/operations.md`。

### 分支与提交

| 动作 | 授权要求 |
| --- | --- |
| `main` 上的跨文件修改 | 先列出文件与原因，取得用户同意 |
| 非 `main` 分支的修改 | 按任务需要直接改，无需事前审核 |
| `main` 上的 `Config` / `Workspace` / `Table` 修改 | 先取得用户同意 |
| 非 `main` 分支的 `Config` / `Workspace` / `Table` 修改 | 无需事前同意（`probability_engine` 除外） |
| `probability_engine` 修改 | 任何分支均须先取得用户同意；任务中点名不算授权，同一任务内须单独确认 |
| 非 `main` 分支的本地提交 | 无需额外审核 |
| `main` 上的提交、合并主线、推送远端、创建 tag、改写 `main` 历史 | 必须取得用户明确同意 |

未经用户明确要求，禁止执行 `git worktree add`、新建或切换分支，或切到游离 HEAD；只能在当前目录与当前分支工作。

### 审查、方案与规则修改

- 纯审查任务只读，不修改文件，也不运行程序或测试；确需运行时先向用户确认。
- 用户要求架构方案时，方案应落到真实文件与 API，并注明仅为方案；方案落地仍需另行授权。
- 修改任何规则文档，无论改动大小，均须先通报用户并取得同意。

## 约束级别

除 `docs/prompts/design.md` 外，本文件及各子文档中的条款均为硬约束。`design.md` 规范可读性与接口品味，重构、整理头文件和风格审查时必须遵守，快速功能迭代时可按需暂缓。
