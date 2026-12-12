# OusiaSheets

> 一款参考 **Apple Numbers** 操作体验的跨平台现代电子表格桌面应用。  
> 基于 **C++20 + Qt 6 Widgets** 构建自由画布与多表交互界面，底层采用 **SQLite** 单文件关系型存储，计算核心采用 **JavaScript 原生混合公式引擎**，并内置面向文档多表的**只读 SQL 查询引擎**。

![OusiaSheets 自由画布概念预览](docs/assets/ui-main-canvas.jpg)

---

## 核心特性愿景

1. **Apple Numbers 风格自由画布（Free-Form Canvas）**
   - 每个工作表（Sheet）是一张无限延展的自由画布，而非单一的“百万行网格”。
   - 同一画布上可并排放置多个独立数据表（Table）、只读 SQL 查询结果表（Query Table）、图表（Chart）、文本框、形状与图片，支持智能对齐辅助线、独立标题行/标题列/表尾行、表格快捷增删行列手柄。
   - 右侧上下文感知的检查器面板（Inspector：格式 / 整理 / 文稿），配合顶部简洁工具栏与工作表标签栏。

2. **SQLite 单文件底层存储（`.ousia`）**
   - 文档本身就是一个标准的 SQLite 3 数据库文件（扩展名 `.ousia`），天然具备 ACID 事务、WAL 增量写入、崩溃恢复与极速局部加载能力。
   - 采用**稳定行列 ID + 稀疏单元格存储**模型，插入/删除/拖拽重排行与列无需全表坐标重写。
   - 开放、清晰的 Schema 设计，支持外部工具直接只读查询、版本演进（Migration）与内置媒体资源管理。

3. **JavaScript 混合公式引擎（JS Formula Engine）**
   - 单元格公式仅采用 JS 混合公式（不支持在单元格中编写 SQL），保留最直观的单元格/区域引用习惯（如 `= A1 + B1`、`= SUM(A1:A10)`、`= 销售表::B2:B20`），同时无缝融合完整现代 JavaScript 表达能力（如 `= A1:A10.filter(x => x > 100).reduce((a, b) => a + b, 0)`）。
   - 支持类 Numbers 彩色引用胶囊（Token Pill）的浮动公式编辑器，以及基于 DAG 依赖图的增量拓扑重算与循环引用检测。
   - 基于 **QuickJS-ng** 嵌入式沙箱运行，具备严格超时中断、内存上限与隔离安全边界，支持用户编写自定义 JS 函数模块。

4. **只读 SQL 查询引擎与查询结果表（SQL Query Engine）**
   - 除单元格 JS 公式外，提供独立的**只读 SQL 查询工作台**与画布上的**只读 SQL 查询结果表（Query Table）**（严格禁止写入与 DDL）。
   - 通过隔离 `:memory:` SQLite 实例与虚拟表投影（`OusiaVTabModule`），直接按表名与标题列名对文档内所有表格执行 `SELECT` / `JOIN` / `GROUP BY` / `WITH` / 窗口函数查询，并实时读取 JS 公式计算值。
   - 查询结果表可作为一等对象摆放在自由画布上，源表变更时自动刷新，并可被矢量图表及下游普通表的 JS 公式直接引用。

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
   详细定义窗口布局、自由画布、多表交互（标题行/列/表尾行、手柄操作、选区与填充）、单元格数据类型与控件、浮动公式编辑器、SQL 查询工作台/查询表、右侧检查器、图表/对象及快捷键体系。
2. **[02. 系统架构设计（System Architecture）](docs/02-system-architecture.md)**  
   阐述 C++20 + Qt 6 分层架构、自由画布渲染与命中测试引擎、命令模式（Undo/Redo）、JS 与 SQL 并发计算线程模型、代码目录规划与构建依赖。
3. **[03. SQLite 存储与数据模型设计（Storage & Schema）](docs/03-sqlite-storage-schema.md)**  
   定义 `.ousia` 文件头规范、PRAGMA 策略、完整 SQLite DDL 表结构（含 `sql_queries` / `query_tables`）、稳定行列 ID 机制、样式复用、事务与自动保存与 Schema 迁移方案。
4. **[04. JS 公式引擎设计（JS Formula Engine）](docs/04-js-formula-engine.md)**  
   规范单元格引用语法糖与 JS 混合语法、词法/AST 转译规则、`RangeView` 运行时对象、DAG 依赖图与增量重算、结构变更时的引用重写、QuickJS-ng 沙箱安全与内置/自定义函数体系。
5. **[05. 研发路线图与质量保障（Roadmap & Testing）](docs/05-roadmap-and-testing.md)**  
   规划 M0–M5 分阶段里程碑、性能指标预算、单元测试/UI 测试/模糊测试策略以及关键技术风险与缓解措施。
6. **[06. SQL 查询引擎设计（SQL Query Engine）](docs/06-sql-query-engine.md)**  
   阐述“单元格不支持 SQL，仅支持只读 SQL 查询”的边界原则、SQL 查询工作台与画布只读查询结果表、`OusiaVTabModule` 虚拟表投影、表级 DAG 联动与 Authorizer 只读沙箱。

---

## 仓库状态

当前处于 **架构与规范设计阶段（M0 之前）**，完整工程文档与 UI 概念图已就绪。后续将按 [05. 研发路线图](docs/05-roadmap-and-testing.md) 启动 M0 工程骨架搭建。
