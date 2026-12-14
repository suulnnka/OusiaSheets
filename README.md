# OusiaSheets

> 一款参考 **Apple Numbers** 操作体验的跨平台现代电子表格桌面应用。  
> 基于 **C++20 + Qt 6 Widgets** 构建自由画布与多表交互界面，底层采用 **SQLite** 单文件关系型存储，计算核心采用 **JavaScript 原生混合公式引擎**，并内置面向文档多表的**只读 SQL 查询引擎**。

![OusiaSheets 自由画布概念预览](docs/assets/ui-main-canvas.jpg)

---

## 核心特性愿景

1. **Apple Numbers 风格自由画布（Free-Form Canvas）**
   - 每个工作表（Sheet）是一张无限延展的自由画布，而非单一的“百万行网格”。
   - 同一画布上可并排放置多个独立数据表（Table）、只读 SQL 查询结果表（Query Table）、图表（Chart）、文本框、形状与图片，支持智能对齐辅助线、固定的标题行与表尾行、鼠标移到表格上才出现的分离式行头和列头、表格快捷增删行列手柄。表格没有阴影，直接放在画布上。
   - 右侧上下文感知的检查器面板（Inspector：格式 / 整理 / 文稿）和工作表标签栏。表格、SQL 查询表、图表、文本框、形状和图片都从菜单栏的“插入”菜单插入，不在工具栏上单列；缩放在“显示”菜单和状态栏里。

2. **SQLite 单文件底层存储（`.ousia`）**
   - 文档本身就是一个标准的 SQLite 3 数据库文件（扩展名 `.ousia`），天然具备 ACID 事务、WAL 增量写入、崩溃恢复与极速局部加载能力。
   - 采用**稳定行列 ID + 稀疏单元格存储**模型，插入/删除/拖拽重排行与列无需全表坐标重写。
   - 开放、清晰的 Schema 设计，支持外部工具直接只读查询、版本演进（Migration）与内置媒体资源管理。

3. **列级 JavaScript 混合公式引擎（Column JS Formula Engine）**
   - **不允许单格公式，公式均为列的属性**（不支持在公式中编写 SQL）：同一公式列的所有数据行共享一份列级 JS 混合公式，新增行自动计算无需拖拽填充。
   - 直观区分绝对与相对坐标：**单元格名即绝对坐标**（如 `B2`、`税率表::B2`；标题行是第 0 行，`B0` 读的是 B 列的标题），**列名即相对当前行坐标**（如 `= 数量 * 单价`、`= A + B`），并支持 **`列名$1` 引用上一行**、**`列名$-1` 引用下一行**（如 `= (余额$1 ?? 0) + 收入 - 支出`），同时无缝融合完整现代 JavaScript 表达能力（如 `= 销售表::B2:B20.filter(x => x > 100).reduce((a, b) => a + b, 0)`）。
   - 支持类 Numbers 彩色引用胶囊（Token Pill）的浮动列公式编辑器，以及基于列订阅 + 行实例 DAG 依赖图的增量拓扑重算与循环引用检测。
   - 基于 **QuickJS-ng** 嵌入式沙箱运行，具备严格超时中断、内存上限与隔离安全边界，支持用户编写自定义 JS 函数模块。

4. **只读 SQL 查询引擎与查询结果表（SQL Query Engine）**
   - 除列级 JS 公式外，提供独立的**只读 SQL 查询工作台**与画布上的**只读 SQL 查询结果表（Query Table）**（严格禁止写入与 DDL）。
   - 通过隔离 `:memory:` SQLite 实例与虚拟表投影（`OusiaVTabModule`），直接按表名与列标题名对文档内所有表格执行 `SELECT` / `JOIN` / `GROUP BY` / `WITH` / 窗口函数查询，并实时读取公式列的最新计算值。
   - 查询结果表可作为一等对象摆放在自由画布上，源表变更时自动刷新，并可被矢量图表及下游普通表的 JS 公式列直接引用。

---

## 技术栈概览

| 层次 | 选型 | 核心理由 |
| --- | --- | --- |
| 开发语言 | C++20 | 高性能渲染与计算内核，强类型建模，与 Qt 6 / SQLite / QuickJS 零胶水层集成 |
| UI 框架 | Qt 6 Widgets（`QGraphicsView` + 自绘） | 跨平台（macOS / Linux / Windows），自由画布图元控制精细，高 DPI 矢量绘制清晰 |
| 存储引擎 | SQLite 3（C API + RAII 封装） | 单文件事务存储、WAL 增量保存、精细掌控 Prepared Statement 与 Savepoint |
| 公式运行时 | QuickJS-ng（ES2023+） | 体积小、启动快、无 Qt 事件循环耦合、原生支持中断回调与内存限制 |
| SQL 查询引擎 | 隔离 `:memory:` SQLite + Virtual Table | 零拷贝只读投影文档多表、Authorizer 严格只读白名单、支持超时中断 |
| 构建与测试 | CMake + Ninja + Catch2 + Qt Test | 现代 C++ 构建流，核心引擎与 UI 交互测试分离 |

---

## 文档导航

本项目的设计文档位于 [`docs/`](docs/) 目录下，建议按以下顺序阅读：

1. **[01. 产品需求与交互规范（PRD & UX Spec）](docs/01-prd-and-interaction.md)**  
   详细定义窗口布局、自由画布、多表交互（固定的标题行与表尾行、悬停出现的分离式行列头、手柄操作、选区与填充）、单元格数据类型与控件、浮动列公式编辑器、SQL 查询工作台/查询表、右侧检查器、图表/对象及快捷键体系。
2. **[02. 系统架构设计（System Architecture）](docs/02-system-architecture.md)**  
   阐述 C++20 + Qt 6 分层架构、自由画布渲染与命中测试引擎、命令模式（Undo/Redo）、JS 与 SQL 并发计算线程模型、代码目录规划与构建依赖。
3. **[03. SQLite 存储与数据模型设计（Storage & Schema）](docs/03-sqlite-storage-schema.md)**  
   定义 `.ousia` 文件头规范、PRAGMA 策略、完整 SQLite DDL 表结构（含 `header_cells` 标题行、`table_cols` 列级公式定义、`sql_queries` / `query_tables`）、稳定行列 ID 机制、样式复用、事务与自动保存与 Schema 迁移方案。
4. **[04. JS 公式引擎设计（JS Formula Engine）](docs/04-js-formula-engine.md)**  
   规范列级公式模型、单元格绝对坐标与列名相对/行偏移（`$1`/`$-1`）混合语法、词法/转译管线、`RangeView` 运行时对象、列订阅/行实例 DAG 依赖图与增量重算、结构变更引用维护、QuickJS-ng 沙箱安全与内置/自定义函数体系。
5. **[05. 研发路线图与质量保障（Roadmap & Testing）](docs/05-roadmap-and-testing.md)**  
   规划 M0–M5 分阶段里程碑、性能指标预算、单元测试/UI 测试/模糊测试策略以及关键技术风险与缓解措施。
6. **[06. SQL 查询引擎设计（SQL Query Engine）](docs/06-sql-query-engine.md)**  
   阐述“表格公式仅支持列级 JS 混合公式，SQL 仅用于只读查询”的边界原则、SQL 查询工作台与画布只读查询结果表、`OusiaVTabModule` 虚拟表投影、表级 DAG 联动与 Authorizer 只读沙箱。

---

## 仓库状态

设计文档里的 M0–M4 已基本实现，M5 完成了一部分（下文列出未做的部分）。约 4.7 万行 C++/JavaScript 源码和约 1.6 万行测试，16 个测试项全部通过（`debug` 与 `asan` 两个预设）。目前只在 Linux（Ubuntu 26.04 / WSL2，Qt 6.10.2，GCC 15）上构建和运行过；Windows 与 macOS 尚未验证。

| 里程碑 | 状态 | 说明 |
| --- | --- | --- |
| M0 工程骨架与 SQLite 存储底座 | 完成 | `ousia_core` / `ousia_storage`，命令栈与撤销重做，Schema 版本 1 → 2 → 3 的迁移 |
| M1 自由画布与 Numbers 风格多表编辑 | 完成 | 画布、表格图元、悬停出现的分离式行列头、行列手柄、自动填充、智能对齐线、剪贴板（整列复制带上列公式） |
| M2 JS 公式引擎与浮动公式编辑器 | 完成 | 列级公式模型、转译器、列订阅 + 行实例依赖图、QuickJS-ng 沙箱、77 个内置函数（含别名）、自定义函数、列公式编辑器 |
| M3 检查器、富格式、数据整理与 SQL 查询 | 基本完成 | 检查器有“列”页；缺暗色主题与分类分组 |
| M4 图表、画布对象与导入导出 | 基本完成 | 缺 XLSX 导入导出 |
| M5 性能打磨与发行 | 部分 | 有查找替换；没有文档快照、安装包 |

### 与设计文档不一致的地方

- **用旧版本程序存下的文件打开时自动迁移到 Schema 版本 3**（文档 03 第 7 节）：先在同目录留一份 `.bak` 备份，再在一个事务里升级，任何一步失败文件都保持原样。
  - 第 1 版的单格公式变成静态数值，不再自动计算，界面会提示一次；需要计算的列请设置列公式。
  - 第 2 版的标题带变成固定的标题行：每张表原来最后一行标题行（写着列名的那一行）成为标题行并排到最前面，它上面的标题行变成数据行（内容不丢）；没有标题行的表补一行空的；原来的标题列变成普通数据列；标题行和数据行之间合并的单元格会被拆开。打开后界面提示一次有多少张表补了标题行、多少行标题行变成了数据行。
- **列级表尾汇总没有实现。** 文档 01 第 5 节和文档 04 第 2 节提到表尾行可以“启用列级表尾汇总”，但没有给出开关、语法和存储位置。现在表尾行只能放静态值；汇总可以用独立汇总表的公式列，或 SQL 查询结果表。
- **行号跟着标题行变了。** 标题行是第 0 行，数据行从 1 开始，所以单元格名比早期版本小 1：以前 `B2` 是第一条数据行，现在是 `B1`，`B0` 是 B 列的标题。列公式按行 id 保存，引用仍然落在原来的那一行上，不受影响；公式的显示文本按新的行号重新生成。表尾行仍是行数（0~5），可以在检查器里调整。
- **重算不占用工作线程。** 文档 02 第 5.1 节要求复杂公式在工作线程里执行；现在的重算在界面线程上按时间片进行（每片默认 12 毫秒，片间让出事件循环），所以耗时的公式会拖慢每一帧，而不会完全卡住界面。
- **条件高亮的自定义 JS 规则（`js_expr`）只在检查器里能编辑，画布不计算它。** 其余规则（数值、文本、日期比较）正常生效。
- **行列表头的下拉箭头菜单用右键菜单实现。** 功能相同（插入、删除、隐藏、排序、转为表尾行或正文行），但没有悬停箭头；选中一列时，菜单里还有“编辑列公式”和“清除列公式”。

### 没有实现的部分

- 暗色主题；分类分组（Categories）。
- XLSX 导入导出。
- 日期单元格双击弹出日期选择器。
- 列级表尾汇总（见上文）。
- 行、列头悬停时的下拉箭头（现为右键菜单）。
- 拖动图表的数据源高亮框来改变数据源（选中图表时会高亮数据源，但不能拖动）。
- 表格自动增高时把下方对象推开（“防重叠自动避让”）。
- 向左或向上拖动增删手柄来删除末尾的空行、空列。
- 查找替换只按显示文本查找，不能按公式或正则查找。
- 查询表的列宽和列顺序不能在画布上调整。
- 文档版本快照、安装包与 `.ousia` 文件关联。

---

## 构建

需要 CMake 3.24 或更高版本、Ninja、支持 C++20 的编译器和带 Widgets、Svg、PrintSupport、Test 模块的 Qt 6.5 或更高版本。装有 Node.js 时会额外运行内置函数库的 JavaScript 测试。

SQLite 3.55.0、quickjs-ng 0.18.0 和 Catch2 3.16.1 在第一次配置时下载到 `third_party/`（不进版本库），每个都有固定的 SHA-256 校验值。离线构建时用 `-DOUSIA_<NAME>_SOURCE_DIR=<目录>` 指向已有的源码，例如 `-DOUSIA_SQLITE_SOURCE_DIR=…`。

```sh
cmake --preset debug            # 或 release、relwithdebinfo、asan
cmake --build --preset debug
ctest --preset debug            # 或 ctest --test-dir build/debug --output-on-failure
```

`asan` 预设开启 AddressSanitizer 和 UndefinedBehaviorSanitizer，并把警告当作错误。CMake 选项：`OUSIA_BUILD_UI`、`OUSIA_BUILD_CLI`、`OUSIA_BUILD_TESTS`（默认都为 `ON`）、`OUSIA_ENABLE_SANITIZERS`、`OUSIA_WARNINGS_AS_ERRORS`。

## 运行

```sh
./build/debug/src/ui/ousia [文件.ousia]
```

`--screenshot <路径.png>` 在启动后把窗口存成图片并退出，`--size 1440x900` 和 `--delay 600` 设定窗口大小和等待的毫秒数；配合 `QT_QPA_PLATFORM=offscreen` 可以在没有显示器的情况下截图。

界面入口：

- 菜单栏：文件、编辑、插入、表格、工作表、对象、显示、帮助。“插入”菜单里有表格、SQL 查询表、图表、文本框、形状和图片；工具栏上只有“公式”“函数”和检查器的开关。
- 每张表格固定有一行标题行，就是第 0 行，数据行从 1 开始编号。标题行不能删除或隐藏；公式可以用标题引用整列（`= 数量 * 单价`），`B0` 读的是 B 列的标题。
- 鼠标移到表格上时，它的左侧和上方出现与表格分离的行头、列头，移开就消失（表格被选中时也是这样）。右键行头或列头打开菜单：插入、删除、隐藏、排序、转为表尾行或正文行，列头菜单里还有“编辑列公式”和“清除列公式”。
- 快捷键与文档 01 第 8 节一致，例如 `Ctrl+N/O/S`、`Ctrl+Z/Y`、`Alt+方向键`插入行列、`Ctrl+Shift+J` 打开 JS 函数库、`Ctrl+Shift+Q` 打开 SQL 查询工作台、`Ctrl+D` 制作对象副本。
- 画布上右键：选中所点的内容并弹出对应的菜单（单元格、整行、整列、表格或对象）。
- 列公式属于整列，对它的每个数据行各计算一次。在数据行的单元格里输入 `=`、按 F2 或双击公式列的数据行、点击列头的 `fx` 徽标、在一列的右键菜单里选“编辑列公式”，或在检查器的“列”页里点“编辑列公式…”，都会打开这一列的浮动公式编辑器；“清除列公式”把这一列变回普通数据列。
- 工作表标签上右键：重命名、复制工作表、导出为 CSV 或 PDF、删除。

## 命令行工具

```sh
./build/debug/src/cli/ousia-cli <命令> …
  new    <file.ousia>                    新建文稿
  info   <file.ousia>                    工作表、表格与单元格数量
  tables <file.ousia>                    列出表格与查询表
  recalc <file.ousia>                    重新计算全部公式和查询表
  set    <file.ousia> <table> <cell> <value> [...]   单元格如 B3（第 0 行是标题行）；只写数值，公式列的数据行不能写
  formula <file.ousia> <table> <column> "=..."      给一列设置公式（列字母 B，或它的标题），--clear 清除
  cells  <file.ousia> <table>            以分隔文本打印表格
  export csv|json <file.ousia> <table> [--out <path>]
  import csv|json <file.ousia> <path> [--name <table>] [--no-header]
  sql    <file.ousia> "<SELECT ...>"      只读查询
  eval   <file.ousia> "<expression>"     计算一个表达式，可以用“表名::B2”引用表格
```

公式只能设置给整列：`formula` 命令、粘贴整列，或界面上的列公式编辑器。导入 CSV/TSV、粘贴文本或 `set` 时，以 `=` 开头的内容保持为文本。

## 测试

`ctest` 共 16 项：14 个 Catch2 套件、内置函数库的 Node 测试和命令行冒烟测试。

| 套件 | 覆盖范围 | 用例 / 断言 |
| --- | --- | --- |
| `ousia_tests_core` | 文档模型（含固定的标题行）、值与格式、解析与格式化 | 39 / 583 |
| `ousia_tests_storage` | Schema、v1 → v2 → v3 迁移、标题行与列公式落盘、WAL、崩溃后重开、媒体 | 29 / 1430 |
| `ousia_tests_formula` | 转译器、依赖图、重算、结构变更、沙箱限制、自定义函数 | 32 / 1042 |
| `ousia_tests_sql` | 只读授权、虚拟表、超时、循环依赖 | 22 / 325 |
| `ousia_tests_io` | CSV、JSON 导入导出 | 18 / 249 |
| `ousia_tests_session` | 会话、持久化、时间片重算、媒体、副本落盘、旧版文件升级后的一次性提示 | 15 / 295 |
| `ousia_tests_commands` | 全部命令的执行、撤销与重做；对象复制与排序 | 43 / 710 |
| `ousia_tests_tableitem` | 表格图元的几何、命中测试与绘制（含悬停出现的行列头） | 16 / 301 |
| `ousia_tests_objectitem` | 图表、文本框、形状、图片与图表绘制 | 15 / 256 |
| `ousia_tests_canvas` | 选择、键盘、编辑、列公式入口、手柄、自动填充、缩放、标签栏 | 34 / 296 |
| `ousia_tests_editors` | 浮动列公式编辑器与底部汇总条 | 6 / 197 |
| `ousia_tests_panels` | 检查器（含“列”页）、JS 函数库、SQL 查询工作台 | 14 / 138 |
| `ousia_tests_services` | 剪贴板（含整列公式）、PDF/PNG/SVG/CSV/JSON 导出与导入 | 12 / 244 |
| `ousia_tests_window` | 整个窗口：真实的按键、鼠标移动和菜单动作、右键菜单 | 10 / 380 |
| `ousia_tests_builtins_js` | 内置函数库（Node） | 46 |
| `ousia_cli_smoke` | 命令行工具 | 28 项检查 |

界面测试在离屏平台（`QT_QPA_PLATFORM=offscreen`）上运行。设置 `OUSIA_SCREENSHOT_DIR=<目录>` 后，`ousia_tests_window` 还会把各个界面的截图存到该目录。

## 目录结构

```
src/
  core/       文档模型、单元格、样式与格式、输入解析、值格式化、JSON、哈希
  storage/    .ousia 文件的读写：Schema、迁移、仓库、媒体
  formula/    JS 公式引擎：转译器、依赖图、QuickJS-ng 运行时、builtins.js
  sql/        只读 SQL 查询引擎：虚拟表模块、授权器
  io/         CSV、JSON 编解码与表格导入
  app/        会话、命令栈、重算协调器、SQL 运行器、全部命令
  cli/        ousia-cli
  ui/         Qt 界面：canvas（画布与编辑器）、inspector、panels、services、主窗口
tests/        与 src 对应的测试目录
cmake/        第三方依赖的下载与固定版本
docs/         设计文档与概念图
```

