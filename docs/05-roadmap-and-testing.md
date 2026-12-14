# 05. 研发路线图与质量保障（Roadmap & Testing）

> 本文档规划 **OusiaSheets** 从零到可发布桌面应用的分阶段里程碑（M0–M5），明确每个阶段的验收标准（Definition of Done）、性能预算、测试矩阵以及关键技术风险应对策略。

---

## 1. 分阶段里程碑规划（M0 – M5）

```mermaid
flowchart LR
    M0["M0: 工程骨架与存储底座<br/>(CMake + SQLite + Core)"] --> M1["M1: 自由画布与多表交互<br/>(Qt6 Canvas + TableItem)"]
    M1 --> M2["M2: JS 公式引擎闭环<br/>(Lexer + DAG + QuickJS-ng)"]
    M2 --> M3["M3: Numbers 富格式与检查器<br/>(控件 + Inspector + 排序筛选)"]
    M3 --> M4["M4: 图表、媒体与导入导出<br/>(矢量图表 + CSV/PDF/XLSX)"]
    M4 --> M5["M5: 性能调优与跨平台发布<br/>(大表压测 + 打包签名)"]
```

### M0：工程骨架与 SQLite 存储底座（约 1–2 周）
- **交付内容**：
  - CMake 3.24+ + Ninja + `CMakePresets.json` 跨平台工程骨架（集成 `Qt 6`、内嵌 `sqlite3`、`QuickJS-ng`、`Catch2`）。
  - `ousia_core` 核心数据结构（`DocumentModel`, `Sheet`, `CanvasObject`, `Table`, `Cell`, `StylePool`, `TableAxisMetrics`）。
  - `ousia_storage` 完整 V1 Schema DDL 初始化、`SchemaMigrator`、基于稳定行列 ID 的读写仓库与 WAL 事务提交。
  - `CommandStack` 最小闭环（新建表、编辑单元格、插入/删除行列、Undo/Redo 并同步落库）。
- **验收标准（DoD）**：
  - Catch2 核心与存储单测全绿（含 WAL 模拟断电重开恢复验证）；
  - 可通过无头测试程序创建 `.ousia` 文件，执行 10,000 单元格读写与行列插入，验证 `sqlite3` CLI 可正确读取 `v_cells_readable`。

### M1：自由画布与 Apple Numbers 风格多表编辑（约 3–4 周）
- **交付内容**：
  - 主窗口框架（工具栏、顶部 Sheet Tab 栏、无限自由画布 `CanvasView`/`CanvasScene`、底部状态栏即时汇总）。
  - `TableGraphicsItem` 视口裁剪自绘引擎（支持固定的标题行/表尾行、悬停出现的分离式行列头、交替行颜色、高 DPI 矢量渲染）。
  - Numbers 标志性表格交互：左上角圆环移动手柄 `(●)`、双击表名重命名、鼠标移到表格上才出现的分离式行列头、拖拽调整行高列宽、拖拽重排行/列、增删行列手柄 `[=]` `[||]` `[○]`。
  - 单元格单选/框选/键盘导航、`InlineCellEditor` 内联编辑、黄点自动填充手柄、对象移动智能对齐辅助线（Smart Guides）、基础剪贴板（内部 + TSV）。
- **验收标准（DoD）**：
  - 同一工作表可平滑摆放 10 张独立表格并自由拖拽吸附对齐；
  - 单张 20,000 行 × 20 列大表滚动与缩放稳定 60 FPS；
  - 所有操作均支持完整 Undo/Redo 并实时自动保存到 `.ousia`。

### M2：列级 JS 混合公式引擎与浮动列公式编辑器（约 3–4 周）
- **交付内容**：
  - `ousia_formula` 完整链路：列级公式模型（不允许单格公式，存储于 `table_cols.formula_ir_json`）、JS 感知词法分析器（支持绝对单元格名、相对列名及 `列名$1` / `列名$-1` 行偏移）、单列一次编译逐行求值的 QuickJS-ng 沙箱运行时（超时/OOM/栈保护）、`RangeView` 宿主绑定。
  - 列订阅 + 行实例级 DAG 依赖图、局部拓扑重算、合法自列行偏移累计递归（如 `余额$1`）、真循环引用 `#CYCLE!` 检测、值相等短路剪枝、混合同步/异步重算调度器。
  - 常用内置电子表格函数库（50+ 核心函数）与自定义 JS 函数编辑器（`custom_functions` 表）。
  - `FormulaPopupEditor` 浮动列公式编辑器：列头 `fx` 入口、JS 语法高亮、列名/偏移与函数补全、点击列头插入相对列胶囊（支持调整 `$1`/`$-1` 偏移）或点击单元格/区域插入绝对坐标胶囊、画布同色选区高亮、结构变更（插删行/重命名表或列标题）自动维护公式显示与结果。
- **验收标准（DoD）**：
  - 支持 `= 数量 * 单价`、`= 金额 * 税率表::B2`、`= (余额$1 ?? 0) + 收入 - 支出`、`= 计划$-1 - 计划`、`= 收入表::B2:B20.filter(x => x > 100).avg()` 及多语句块；
  - 恶意公式 `= { while(true){} }` 在设定超时内安全返回 `#TIMEOUT!`，主界面零卡顿；
  - 插入/删除/重排行与列、重命名表或列标题后，跨表与本表列公式 100% 保持语义与结果正确。

### M3：Numbers 风格检查器、富格式、数据整理与 SQL 只读查询（约 4 周）
- **交付内容**：
  - 右侧上下文感知检查器面板（`格式` / `整理` / `文稿`）。
  - 全部单元格数据格式与交互控件：数字、货币、百分比、日期时间、时长、复选框、星级评分、滑块、步进器、弹出式菜单。
  - 合并/拆分单元格、条件高亮规则（支持自定义 JS 规则）、多列排序与多条件筛选（`filtered_out` 非破坏性隐藏）、粘性冻结标题行。
  - **`ousia_sql` 只读 SQL 查询引擎**：隔离 `:memory:` SQLite 实例、`OusiaVTabModule` 虚拟表投影、`sqlite3_set_authorizer` 只读白名单、超时与行数保护、SQL 查询工作台（Schema 浏览器 + 自动补全 + 结果预览）以及画布只读 **SQL 查询结果表（`QueryTableItem`）**（纳入全局 DAG，支持源表变更自动刷新与下游 JS 列公式引用）。
  - 亮色/暗色主题完整适配与内置表格样式预设模板。
- **验收标准（DoD）**：
  - 拖动滑块单元格或点击复选框可实时驱动关联 JS 公式列与状态栏刷新；
  - 筛选/排序与公式重算、撤销/重做完全兼容；
  - 在 SQL 查询台执行多表 `JOIN` / `GROUP BY` / 窗口函数可正常出结果并一键生成画布只读查询表；任何 `INSERT` / `UPDATE` / `DELETE` / `DROP` 语句被 Authorizer 100% 拦截；查询表与普通表之间若出现循环依赖可准确报 `#SQL_CYCLE!`。

### M4：矢量图表、画布富对象与导入导出（约 3 周）
- **交付内容**：
  - 自绘矢量 `ChartGraphicsItem`（柱状图、堆叠柱状图、折线图、面积图、饼图/环图、散点图），支持同时绑定普通表格与只读 SQL 查询结果表，选中图表高亮关联数据源区域。
  - 文本框（`TextBoxItem`）、基础矢量形状（`ShapeItem`）、内嵌图片（`ImageItem` + `media_assets` SHA-256 去重存储）。
  - 导入导出：CSV/TSV 双向互操作（含 SQL 查询结果导出）、JSON 导入、高清矢量 PDF 打印/导出（基于 `QPdfWriter` 复用画布绘制管线）、PNG/SVG 导出、基础 XLSX 导入导出。
- **验收标准（DoD）**：
  - 修改普通表格源数据时，经 SQL 查询表聚合后驱动的同画布图表毫秒级实时更新；
  - 导出的 PDF 保留多表版面、矢量文字与清晰矢量图表。

### M5：性能调优、打磨与跨平台发行（约 2 周）
- **交付内容**：
  - 内存占用与启动耗时 Profiling、大表/复杂公式/重型 SQL 联表压测优化、可选文档版本快照（Snapshots）。
  - 全局查找与替换（支持按值/按列公式/正则搜索）。
  - 跨平台打包与分发：macOS `.dmg`（通用架构）、Windows 安装包 / 便携包、Linux AppImage / Flatpak，关联 `.ousia` 文件图标与双击打开。

---

## 2. 性能指标预算（Performance Budgets）

在主流开发机（8 核 CPU、16 GB 内存、SSD）上，各关键路径需持续通过基准测试（Benchmark）守护以下红线：

| 指标场景 | 目标预算 | 测量方式 |
| --- | --- | --- |
| 应用冷启动至首帧可交互 | `< 500 ms` | 启动打点计时 |
| 打开 10,000 单元格（含 2,000 公式行缓存）`.ousia` 文件首屏渲染 | `< 200 ms` | 分阶段加载基准 |
| 切换工作表（Sheet Tab） | `< 16 ms` | 单帧内完成场景切换 |
| 单张 50,000 行表格画布滚动与缩放帧率 | `>= 60 FPS` | `TableGraphicsItem::paint` 平均耗时 `< 6 ms` |
| 单格提交编辑 + SQLite WAL 事务落盘 | `< 2 ms` | Storage Benchmark |
| 1,000 个受影响公式行的增量拓扑重算 | `< 30 ms` | Formula Engine Benchmark |
| 10,000 行双表 SQL `JOIN + GROUP BY` 虚拟表查询 | `< 50 ms` | SQL Query Engine Benchmark |
| 50,000 行表格顶部插入 1 行（含 SQLite 落盘） | `< 10 ms` | 稳定行列 ID + 间隙排序键验证 |

---

## 3. 测试与质量保障体系

### 3.1 四层自动化测试金字塔

| 测试层级 | 框架 | 覆盖重点 |
| --- | --- | --- |
| **1. 核心单元测试** | Catch2 v3 | `TableAxisMetrics` 二分定位、合并单元格拆分边界、样式哈希去重、自动填充序列推断、所有内置函数边界值 |
| **2. JS 公式与 SQL 查询专项测试** | Catch2 + LibFuzzer | JS 与绝对单元格/相对列名/`列名$1`/`列名$-1` 词法消歧、首末行偏移越界返回 `null`、自列累计递归与真循环 `#CYCLE!` 检测、行列增删重排与列标题重命名引用维护、QuickJS 超时/OOM 沙箱测试；SQL 虚拟表列名/类型投影、只读 Authorizer 写操作拦截（`INSERT`/`UPDATE`/`DELETE`/`DROP`/`ATTACH`/`PRAGMA`）、慢查询超时中断、表级循环依赖 `#SQL_CYCLE!` |
| **3. 存储与崩溃恢复测试** | Catch2 + SQLite | WAL 事务回滚、模拟进程中途强杀后重开一致性、高并发只读访问、Schema V1->Vn 迁移回归、`VACUUM INTO` 完整性校验 |
| **4. UI 与端到端交互测试** | Qt Test (`QTest`) | 画布点击选中、拖拽移动与智能对齐吸附、手柄增删行列、列头 `fx` 打开列公式编辑器并点选列头/单元格插入胶囊、SQL 工作台运行查询并生成画布只读查询表、快捷键与 Undo/Redo 全流程 |

### 3.2 静态分析与内存安全
- CI 默认开启 **AddressSanitizer（ASan）+ UndefinedBehaviorSanitizer（UBSan）** 运行全部 `ousia_core` / `ousia_formula` / `ousia_sql` / `ousia_storage` 测试，严格验证 QuickJS-ng `JSValue` 引用计数与 SQLite Virtual Table 游标生命周期零内存泄漏！
- 启用 `clang-tidy` 检查现代 C++20 规范与 RAII 资源管理。

---

## 4. 关键技术风险与缓解策略

| 风险项 | 潜在影响 | 缓解策略 |
| --- | --- | --- |
| **JS 语法与列名/单元格坐标歧义**（如局部变量 `a` vs 大写列字母 `A`、`B$-1` 负偏移 vs 减法运算符、`{ A: 1 }` 对象字面量 vs `A:B` 整列区域） | 转译错误导致合法 JS 报错或意外读错列/单元格 | 采用完整 JS 词法状态机（含 `$[-]?\d+` 紧邻偏移识别、正则/模板字符串嵌套计数）+ 轻量作用域跟踪；强制裸列字母大写且废除 `$A$1` 锁定符；编辑器实时以**彩色胶囊**可视化已识别引用，所见即所得无黑盒 |
| **QuickJS-ng C API 内存泄漏或跨线程误用** | 长时间计算后内存增长或段错误 | 严格封装 C++20 RAII 句柄（`JsValueGuard`、`JsContextGuard`）；每个 Worker 独占独立 `JSRuntime` 绝不跨线程共享 `JSValue`；CI 强制开启 ASan + `JS_FreeRuntime` 泄漏断言 |
| **用户 SQL 写库风险或笛卡尔积慢查询** | 破坏 `.ousia` 数据或阻塞主线程 | 严格使用独立 `:memory:` 只读虚拟表实例（完全隔离物理数据库），叠加强制 `sqlite3_set_authorizer` 白名单 + `sqlite3_progress_handler` 超时中断 + 50,000 行截断上限，且重查询异步运行在 Compute Worker |
| **跨表大范围公式或整列递推引发重算风暴** | 每次敲字卡顿主线程 | 列级单次编译复用字节码 + 列订阅/行实例级精准标脏 + 值相等短路剪枝 + 12ms 主线程时间片预算超限自动移交 Worker 异步计算 + `calcEpoch` 过期取消 |
| **自绘表格文本排版与高 DPI 模糊** | 界面观感粗糙、大表重绘慢 | 使用 `QFontMetricsF` + `QStaticText` 缓存格式化后的单元格文本，遵循设备像素比 `devicePixelRatio` 像素对齐网格线，严格视口裁剪 |
| **SQLite 文件被外部程序长期持锁** | 保存失败或 WAL 无限膨胀 | 开启 `WAL` + `busy_timeout = 3000`；外部查询提示以只读模式（`?mode=ro`）打开；后台定时 Passive Checkpoint，退出时 Truncate Checkpoint |
