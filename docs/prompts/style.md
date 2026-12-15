# C++ 代码风格（硬规则）

## C++ 语法约束

以下约束适用于所有新增和修改的 C++ 代码：

- 类型转换：禁止 `static_cast`。确有必要时使用 C 风格 `(typename) value`，必要性见 `design.md`。为消除 MinGW `-Wall` 的有符号/无符号比较告警，允许在比较表达式中将 `std::size_t` 转为 `int` 或 `mss::size_t`。
- 循环与 `auto`：`for` 循环和范围 `for` 必须显式写出变量类型。禁止 `auto`，仅允许用于结构化绑定（`auto [x, y] = value`）与 lambda 变量（`auto fn = ...`）。正向与反向索引循环写法保持一致：

  ```cpp
  for (int i = 0; i < (int)items.size(); ++i)
  for (int i = (int)items.size() - 1; i >= 0; --i)
  ```

- 禁止 `switch`，沿用 `if / else`。
- 继承与多态：全项目禁止类继承、`virtual` 与 `override`。
- 作用域与函数组织：禁止匿名 namespace，禁止文件或命名空间作用域的 `static` 函数和变量。函数内 `static` 仅允许用于只读常量表、`Workspace` 的线程局部存储以及 `Table` 的进程级存储。模块内部实现归属到对应类型。
- 成员函数：函数一律定义为非 `static` 成员函数，优先通过现有对象调用，其次构造空壳对象调用；禁止 `static` 成员函数。类的 `static` 数据成员仅允许只读常量表，可变状态按 `Pool`、`Workspace`、`Table` 组织。
- 禁止 `std::move` 和 `explicit`。
- 禁用 `std::optional` 与 `std::span`。

## 构造与头文件结构

禁止在 `struct` / `class` 字段声明处写默认成员初始化（例如 `int count = 0;`、`bool enabled = false;`、`Value value{};`）。

- 除可暂缓的非性能敏感快速原型外，每个模块头文件只保留一个外层算法类型打头，公开区在前、底部仅保留单个 `private:` 区块，不得 `public:` 与 `private:` 交替出现。

## 诊断与终止

- 显式异常退出统一使用 `code/core/assert.h` 中的 `assert_(false, "中文错误信息")`。
- 条件断言统一使用 `assert_(条件, "中文错误信息")`，可继续执行的内部告警使用 `warn_("中文告警信息")`。
- 禁止使用标准 `assert`、`exit` / `std::exit`、`abort`、`terminate` 等绕过项目诊断的终止方式，也不得用异常路径上的非零返回码替代显式异常退出。仅 `core/assert.h` 内部封装底层终止操作属于实现例外，调用方不得仿效。
