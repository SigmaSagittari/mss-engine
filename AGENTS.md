# 仓库 Agent 入口

本仓库只维护 `code/`。

`TODO.md` 和旧注释里的草案、快照、待办，都不是当前工作的授权或规范。

本项目是 C 风格的 C++ 高性能计算库：精简、直接、性能优先。因此不为使用 C++ 特性增加抽象、包装、胶水层或重复状态。

- 代码风格与类型组织见 `style.md`（`docs/prompts/style.md`）。
- 实现约束见 `implementation.md`（`docs/prompts/implementation.md`）。
- 说话与回复方式见 `howToSpeaking.md`（`docs/prompts/howToSpeaking.md`）。

## 优先级

发生冲突时按下面的顺序，序号越小越优先：

1. 用户当前明确要求。
2. 本文件的作用域和授权规则。
3. `CODE_REVIEW_PROMPT.md`。
4. 任务对应的子文档（style / implementation / test / operations）。
5. 现有代码和相邻实现——只作为风格与 API 证据，不是授权。
6. 架构草案、TODO、旧注释、旧批准——不是当前授权。

文档之间冲突时，指出冲突并问用户，不要自己选一个执行。

每条规则只写在它的归属文档里，其他文档只引用。引用与归属文档不一致时，以归属文档为准，并把引用改回去。规则归属见 `docs/README.md`。

## 任务开始时读取

按任务类型读，而且要完整读：

| 任务 | 要读的文件 |
| --- | --- |
| 写代码或审查代码 | `docs/prompts/CODE_REVIEW_PROMPT.md` |
| 涉及 C++ | 再加 `docs/prompts/style.md` |
| 修改实现代码 | 再加 `docs/prompts/implementation.md` |
| 新增或修改测试 | 再加 `docs/prompts/implementation.md` 和 `docs/prompts/test.md`（两份都要） |
| 运行程序、测试、benchmark、下载工具，或需要用户手动操作 | 再加 `docs/prompts/operations.md` |

反过来：不要加载与当前任务无关的子文档，也不要把整片无关源码灌进上下文。

## 授权与范围

### 改哪些文件

- 只改完成任务所需的最小文件集。
- 保留用户已有修改。

### 临时文件

- 任务所需的临时文件可以自由新增、修改，无需另行确认。
- 临时测试的入口、目录和构建方式，可以用现有工具自行确定。
- 临时驱动、可执行文件、CSV、日志等产物都留在临时目录，禁止写进源码目录。
- 结束后自行删除本次生成的临时文件。

### 分支与提交

| 动作 | 要求 |
| --- | --- |
| `main` 上的跨文件修改 | 先列出文件和原因，取得用户同意 |
| 非 `main` 分支的修改 | 按任务需要改，不需要事前审核 |
| `main` 上的 `Config` / `Workspace` / `Table` 修改 | 先取得用户授权 |
| 非 `main` 上的 `Config` / `Workspace` / `Table` 修改 | 不需要授权（`probability_engine` 除外） |
| `probability_engine` 修改 | 任何分支都先取得授权；任务里点名不算授权，同一任务内要重复确认 |
| 非 `main` 分支的本地提交 | 不需要额外审核 |
| `main` 上的提交、合并主线、上传远端、创建 tag、改写 `main` 历史 | 都必须用户明确同意 |

- 未经用户明确要求，禁止执行 `git worktree add`、新建或切换分支，或切到游离 HEAD；只能在当前目录与当前分支工作。

### 审查任务

- 纯审查任务只读：不改文件、不运行程序或测试。
- 纯审查任务需要运行时，先问用户。

### 改规则

修改规则本身，无论大小，都必须先通报用户并取得审批。

### 进程级 Table

`Table` 由多个线程共享。扩容时严禁搬动正在被并发读取的内存。按索引动态追加的表统一使用 [vector.h](code/core/datastructure/vector.h) 的 `extendableVector<T>`，以只追加、写锁和 acquire/release 发布保住已发布元素的地址。每个实例自带 32 个原子指针槽，严禁用作普通临时容器。完整规约见 [style.md 的 Table 章节](docs/prompts/style.md#table)。

### 授权从哪来

- 架构草案、TODO、旧任务的批准，以及你自己对用户意图的猜测，都不是当前实现授权。
- 用户明确要求架构方案时：方案要落到真实文件和 API，并说明它只是方案。
- 方案的实现仍要另行授权。

---

本文件和子文档里的每一条都是硬约束，没有「建议」级别。

## 常见需求

用户说的「真实盘面」，通常指：

- 当前局面必须猜，不是残局——候选摆法数量超过 UI 设置里的暴力阈值；
- 而且是由真实策略（如 `lowrisk`）真实发生的实战盘面。

一个盘面是如何被发生的，可以在 `test::performance` 里读到。
