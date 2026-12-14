# 02. 系统架构设计（System Architecture）

> 本文档定义 **OusiaSheets** 的软件分层架构、Qt 6 自由画布渲染引擎、命令与撤销框架、多线程计算模型以及 CMake 模块化工程组织。

---

## 1. 核心架构原则

1. **核心内核与 UI 严格解耦（Headless Core）**：
   - 领域模型（`ousia_core`）、公式引擎（`ousia_formula`）、存储引擎（`ousia_storage`）均采用**纯标准 C++20** 编写，**零 Qt 依赖**。
   - 收益：核心逻辑可独立编译为极速单元测试、无头批处理 CLI 工具（如命令行重算并导出 CSV/PDF），且避免将 `QObject` 线程亲和性带入计算与存储层。
2. **单一数据源（Single Source of Truth）**：
   - 内存中的 `DocumentModel` 是当前工作簿的唯一权威状态；UI 画布、检查器与状态栏仅作为视图观察者订阅变更事件（`DocumentChangeEvent`），不私自持有业务真相。
   - 所有状态变更必须通过**命令对象（Command）**执行，保证 Undo/Redo、公式脏标记传播与 SQLite 事务持久化三位一体。
3. **自由画布全自绘矢量管线**：
   - 不使用 `QGraphicsProxyWidget` 嵌套 `QTableView` 或 `QChartView`（代理控件在高倍缩放、高 DPI、文本抗锯齿、命中测试和数十张表同屏时均存在严重缺陷）。
   - 所有画布图元（表格、图表、形状、文本、图片）均为原生 `QGraphicsObject` 子类，基于 `QPainter` 矢量自绘，仅在单元格/公式进入编辑态时在视口浮层挂载临时 Qt 编辑控件。
4. **稳定内部 ID 架构**：
   - Sheet、CanvasObject、Table、Row、Column 均拥有不可变的 64 位整数主键 ID（`EntityId`），视觉顺序与 ID 解耦，使行列插入、删除、拖拽重排及跨表引用维护成本降到最低。

---

## 2. 总体分层架构

```mermaid
flowchart TB
    subgraph UI["UI 交互与表现层 (ousia_ui · Qt 6 Widgets)"]
        MainWin["MainWindow / SheetTabBar / Toolbar"]
        CanvasView["CanvasView (QGraphicsView) & CanvasScene"]
        Items["TableItem / ChartItem / ShapeItem / TextItem / ImageItem"]
        Overlay["Overlay Layer (选区/黄点填充/智能对齐线/引用高亮)"]
        Editors["浮动编辑器 (InlineCellEditor / FormulaPopupEditor)"]
        Inspector["InspectorSidebar (格式 / 整理 / 文稿)"]
    end

    subgraph APP["应用编排与命令层 (ousia_app · C++20 + Qt Bridge)"]
        DocSession["DocumentSession (生命周期 / 自动保存 / 信号桥接)"]
        CmdMgr["CommandStack (Undo / Redo / 操作合并)"]
        RecalcCoord["RecalcCoordinator (异步重算调度与取消)"]
        Clipboard["Clipboard & Import/Export Services"]
    end

    subgraph CORE["核心领域与计算层 (纯 C++20 · 无 Qt 依赖)"]
        Model["DocumentModel (Sheet / CanvasObject / Table / Cell / Style)"]
        Formula["ousia_formula (Lexer / AST Transpiler / DAG / QuickJS-ng)"]
        SqlEngine["ousia_sql (只读 :memory: SQLite / Virtual Table / Authorizer)"]
        Layout["TableLayoutEngine (行高列宽前缀和 / 合并单元格索引 / 视口裁剪)"]
    end

    subgraph STORAGE["持久化层 (ousia_storage · SQLite 3 C API)"]
        Repo["SqliteDocumentRepository (RAII / Prepared Statements / WAL)"]
        Migrator["SchemaMigrator (user_version 演进)"]
        MediaStore["BlobMediaStore (图片/附件去重存储)"]
    end

    UI --> APP
    APP --> CORE
    APP --> STORAGE
    CORE <--> STORAGE
```

### 2.1 模块职责与依赖方向

| 模块库名 | 类型 | 依赖 | 核心职责 |
| --- | --- | --- | --- |
| `ousia_core` | 静态库（纯 C++20） | 无第三方 UI 库 | 文档对象模型、稳定 ID 分配、稀疏单元格矩阵、样式池、表格行列几何索引（前缀和）、事件定义 |
| `ousia_formula` | 静态库（纯 C++20） | `ousia_core`, `quickjs-ng` | 列级 JS 混合公式词法分析、绝对单元格与相对列/行偏移（`$1`/`$-1`）转译、结构引用维护、列订阅/行实例 DAG 依赖图与拓扑排序、QuickJS-ng 沙箱求值、内置函数库 |
| `ousia_sql` | 静态库（纯 C++20） | `ousia_core`, `sqlite3` | 隔离 `:memory:` SQLite 只读查询运行时、`OusiaVTabModule` 虚拟表投影、`sqlite3_set_authorizer` 只读守卫与表级依赖提取 |
| `ousia_storage` | 静态库（纯 C++20） | `ousia_core`, `sqlite3` | `.ousia` 数据库读写、增量事务落盘、WAL 管理、Savepoint、崩溃恢复、媒体 BLOB 管理、Schema 迁移 |
| `ousia_io` | 静态库（纯 C++20） | `ousia_core` | CSV/TSV/JSON/XLSX 导入导出器 |
| `ousia_app` | 静态库（C++20 + `Qt6::Core`） | 上述所有内核库 | `DocumentSession`、命令栈（`CommandStack`）、异步重算与 SQL 刷新协调器、将核心变更事件桥接为 Qt Signal |
| `ousia_ui` | 可执行程序 / 库（`Qt6::Widgets`） | `ousia_app`, `Qt6::Widgets`, `Qt6::Svg`, `Qt6::PrintSupport` | 主窗口、自由画布与自绘表格/查询表/图表图元、智能对齐线、浮动公式编辑器、SQL 查询工作台、右侧检查器、打印/PDF 导出 |

---

## 3. 自由画布与自绘表格渲染引擎（Qt 6）

### 3.1 场景与视口分层（`CanvasScene` / `CanvasView`）
每个工作表（Sheet）对应一个独立的 `CanvasScene`（切换 Sheet Tab 时切换 `CanvasView::setScene(...)`，无需重建图元，切换延迟 < 5ms）。

`CanvasScene` 按 Z-Value 划分为 5 个清晰的逻辑层：

| Z-Layer | Z 范围 | 内容 |
| --- | --- | --- |
| `BackgroundLayer` | `< 0` | 画布背景色、可选点阵/网格、打印分页预览虚线 |
| `ContentLayer` | `0 ~ 9999` | 用户放置的画布对象（`TableItem`、`ChartItem`、`ShapeItem`、`TextItem`、`ImageItem`），按对象 `z_index` 排序 |
| `TableChromeLayer` | `10000 ~ 10999` | 当前激活表格的专属交互装饰：左上角 `(●)` 移动手柄、表格标题、行列标尺（A/B/C、1/2/3）、增删行列手柄 `[=]` `[||]` `[○]` |
| `SelectionLayer` | `11000 ~ 11999` | 单元格蓝色选区边框、黄点自动填充手柄、公式编辑态彩色引用高亮框（可拖拽调整边界） |
| `GuideLayer` | `12000+` | 拖拽对象时的智能对齐参考线（Smart Guides）、等距指示器、拖拽重排行/列的插入指示线、画布框选橡皮筋 |

### 3.2 `TableGraphicsItem` 高性能渲染策略
针对单表可能包含数万行/数百列的场景，`TableGraphicsItem` 绝不逐个创建“单元格子图元”，而是作为**单个自定义图元**采用视口裁剪绘制：

1. **几何前缀和索引（`TableAxisMetrics`）**：
   - 维护行高与列宽的累计前缀和数组 `rowOffsets[]`、`colOffsets[]`（结合隐藏行/筛选行跳过标记）。
   - 在 `paint(QPainter* painter, const QStyleOptionGraphicsItem* option, ...)` 中，获取 `option->exposedRect`（已自动裁剪到当前屏幕可见区域与脏矩形）。
   - 通过 `std::lower_bound` 二分查找，在 $O(\log R + \log C)$ 时间内精确算出可见行区间 `[rStart, rEnd]` 与可见列区间 `[cStart, cEnd]`。
2. **表格本体、行头列头与分层绘制顺序**：
   - 表格本体是一个圆角矩形，直接放在画布上：没有卡片边距，也没有投影。表格名称单独占表格上方的一行，始终显示。
   - **行头与列头是与表格分离的悬浮标签**（与表格之间留 5px 间隙，每个标签之间也留间隙）：**只在鼠标移到表格上时出现，移开即消失**，表格是否处于激活（选中）状态不影响这一点。它们所在的位置平时留空，所以出现和消失时表格本身不移动。显示时它们照常参与命中测试（单击选整行/整列、拖动边界改行列尺寸、`fx` 徽标打开列公式）。激活的表格另外显示移动手柄与右侧/底部的增删行列手柄。
   - `CanvasInteractionController` 在每次鼠标移动、按下和右键菜单事件上按**表格外框**（单元格区域 + 周围间隙 + 行头列头带 + 名称行）重新判定悬停目标，视口收到 `Leave` 事件时清空；为此画布视口开启了鼠标跟踪（`viewport()->setMouseTracking(true)`）。
   - Pass 1：交替行斑马纹 & 标题行/表尾行背景底色（标题行固定是第 0 行，没有标题列带）；
   - Pass 2：可见单元格自定义背景填充（含条件高亮覆盖）；
   - Pass 3：合并单元格遮罩与网格线（先细网格，后粗分隔线：标题区与正文区分隔线）；
   - Pass 4：单元格内容（缓存 `QStaticText` / 格式化文本布局、或直接绘制复选框/星级/滑块/弹出菜单胶囊）；
   - Pass 5：错误角标（红色小三角，悬停显示该行公式求值错误详情）、公式列列头 `fx` 徽标、溢出截断提示。
3. **粘性标题冻结（Sticky Headers）**：
   - 当表格开启“冻结标题行”且画布视口滚动到表格内部时，`paint()` 在最后额外将标题行平移到视口边缘重绘一层（带轻微底部投影线，仅此一处，不是表格的投影），交互命中测试同步考虑偏移量。

### 3.3 精确命中测试与交互状态机（Canvas Interaction Controller）
`CanvasView` 不把复杂鼠标逻辑散落在各个图元内，而是统一交由 **`CanvasInteractionController` 状态机**调度：

```mermaid
stateDiagram-v2
    [*] --> Idle
    Idle --> DraggingObjects : 拖拽对象/表格圆环手柄
    Idle --> ResizingObject : 拖拽对象缩放控点
    Idle --> SelectingCells : 在表格内按下左键
    Idle --> ResizingAxis : 拖拽行列标尺分隔线
    Idle --> ReorderingAxis : 拖拽已选中的行头/列头
    Idle --> AutofillDragging : 拖拽普通数据列选区边缘黄点手柄
    Idle --> TableHandleDragging : 拖拽增删行列手柄 [=] [||] [○]
    Idle --> RubberBandSelecting : 在空白画布拖拽
    Idle --> EditingCellText : 双击普通数据格或标题格 / 直接输入非'='字符
    Idle --> EditingFormula : 点击列头 fx / 输入'=' / 双击公式列数据格

    EditingFormula --> PickingFormulaRef : 公式态下点击列头（相对列）或单元格/区域（绝对坐标）
    PickingFormulaRef --> EditingFormula : 释放鼠标，插入/更新引用胶囊

    DraggingObjects --> Idle : 释放鼠标（提交 MoveObjectsCommand）
    SelectingCells --> Idle : 释放鼠标
    AutofillDragging --> Idle : 释放鼠标（提交 AutofillCommand）
    EditingCellText --> Idle : Enter/Tab/点击外部（提交 EditCellCommand）
    EditingFormula --> Idle : Enter/点击✓（提交 SetColumnFormulaCommand）
```

### 3.4 浮动编辑控件架构
- **`InlineCellEditor`**：挂载于 `CanvasView::viewport()` 上方的无边框自适配 `QPlainTextEdit`，随画布缩放比（`transform().m11()`）实时缩放字体大小，当文本超出单元格宽度时自动向右侧（或向下换行）平滑扩张。
- **`FormulaPopupEditor`**：挂载于主窗口/视口的自定义浮动列公式面板（支持标题条拖拽），内部基于自定义 `QTextEdit` + `QSyntaxHighlighter` + 自定义对象替换字符（`QTextObjectInterface`）实现**区分绝对单元格引用、相对列引用及上下行偏移（`$1`/`$-1`）的彩色引用胶囊（Token Pill）**。

### 3.5 `ChartGraphicsItem` 矢量图表引擎
- 基于 `QPainter` 自研轻量矢量图表渲染器（支持柱状图、折线图、面积图、饼图/环图、散点图）。
- 优势：
  - 完美支持画布任意比例无损缩放（25%–400%）；
  - 与 `QPrinter` / `QPdfWriter` / `QSvgGenerator` 共享同一套绘制代码，PDF 导出即高清矢量图；
  - 图表视觉样式完全贴合 Apple Numbers 的极简现代配色（柔和圆角柱体、网格细线、悬浮数据标签）。

---

## 4. 命令系统与增量持久化闭环

所有用户修改动作均封装为可逆的 `ICommand`：

```cpp
namespace ousia::app {

struct CommandContext {
    core::DocumentModel& model;
    formula::FormulaEngine& formulaEngine;
    storage::SqliteDocumentRepository& repository;
    std::vector<core::DocumentChangeEvent> emittedEvents;
};

class ICommand {
public:
    virtual ~ICommand() = default;
    virtual std::string label() const = 0;           // 如 "编辑单元格 B3"、"插入 2 行"
    virtual uint64_t mergeId() const { return 0; }   // 非 0 时支持同类连续微调合并
    virtual bool tryMerge(const ICommand& next) { return false; }

    virtual void execute(CommandContext& ctx) = 0;
    virtual void undo(CommandContext& ctx) = 0;
};

} // namespace ousia::app
```

### 4.1 单次命令执行的原子事务流程

```mermaid
sequenceDiagram
    participant UI as Qt UI / Inspector
    participant Stack as CommandStack
    participant Model as DocumentModel
    participant DB as SQLite (WAL)
    participant FE as FormulaEngine (DAG)

    UI->>Stack: pushAndExecute(SetColumnFormulaCommand)
    Stack->>DB: BEGIN IMMEDIATE
    Stack->>Model: 应用模型变更（更新列公式定义 / 单元格 / 行列 / 样式）
    Stack->>DB: 写入本次增量 Delta（Prepared Statements）
    Stack->>FE: 通知受影响列/行（更新列级 IR / 依赖边 / 标记脏行实例）
    FE->>Model: 同步快速重算（预算 <= 16ms）或投递异步重算任务
    FE->>DB: 写入最新缓存求值结果（cached_value）
    Stack->>DB: COMMIT
    Stack-->>UI: 广播 DocumentChangeEvent（增量重绘受影响图元与检查器）
```

> **设计要点**：
> - 对于高频连续拖拽动作（如拖动滑块单元格、拖拽列宽、拖拽对象移动），拖拽过程中仅更新内存状态并触发实时预览重绘；松手（`mouseReleaseEvent`）时才提交最终 `Command` 并写入 SQLite 事务，避免拖拽过程产生上百条撤销记录与磁盘 I/O 抖动。

---

## 5. 并发与线程模型

为了在包含复杂 JS 公式或上万行大表时仍维持 60 FPS UI 流畅度，采用清晰的 3 类线程职责划分：

| 线程 | 职责 | 约束 |
| --- | --- | --- |
| **UI 主线程** | Qt 事件循环、画布绘制、命令执行、`DocumentModel` 写操作、极短耗时（< 12ms）同步重算 | 禁止在主线程执行耗时 SQLite Full Checkpoint、复杂 SQL 关联查询或未知耗时的重型 JS 循环 |
| **公式与 SQL 计算工作线程（Compute Worker）** | 持有独立的 QuickJS-ng `JSRuntime` 与隔离只读 `:memory:` SQLite 实例，消费带 `epoch` 版本号的异步重算与 SQL 查询刷新任务 | 每次用户新编辑都会递增全局 `calcEpoch`；JS 中断回调与 `sqlite3_progress_handler` 均检查 `epoch`，发现过期立即中止，绝不回写脏结果 |
| **I/O 与后台维护线程** | 周期性 SQLite `WAL` PASSIVE Checkpoint、大图缩略图解码、CSV/XLSX/PDF 导入导出 | 通过独立只读数据库连接（SQLite WAL 模式下读写完全并发无阻塞）或安全队列协作 |

### 5.1 混合同步/异步重算策略（Hybrid Recalc）
- 绝大多数编辑（修改一个数字触发 10~200 个受影响的公式列数据行重算）在主线程同步计算耗时 < 2ms，立即同步刷新无闪烁。
- `RecalcCoordinator` 设置主线程**时间片预算（默认 12ms）**：
  - 按拓扑顺序同步执行脏公式行重算；
  - 若 12ms 内全部算完，本帧直接出最终结果；
  - 若超出 12ms，或触发了跨表 SQL 查询结果表刷新，立即将剩余脏节点打包为不可变数据快照移交 Compute Worker 异步求值，受影响单元格/查询表先保留原值并显示轻量计算中指示，Worker 每完成一批（每 30ms 或完成全部）通过队列回传主线程更新缓存值与画面。

---

## 6. 工程目录结构与构建系统

### 6.1 仓库目录规划

```text
OusiaSheets/
├── CMakeLists.txt                  # 根 CMake 配置（C++20, 统一编译选项, Sanitizer 开关）
├── CMakePresets.json               # Debug / Release / ASan / RelWithDebInfo 预设
├── docs/                           # 设计文档集（本目录）
├── third_party/                    # 第三方源码或 FetchContent 配置（sqlite3, quickjs-ng, catch2）
├── src/
│   ├── core/                       # ousia_core（纯 C++20 领域模型）
│   │   ├── model/                  # Document, Sheet, CanvasObject, Table, QueryTable, Cell, Style, Chart
│   │   ├── layout/                 # TableAxisMetrics, MergedRangeIndex, SmartGuideSolver
│   │   └── types/                  # EntityId, CellValue, CellFormat, ErrorCode
│   ├── formula/                    # ousia_formula（纯 C++20 列级 JS 公式引擎）
│   │   ├── lexer/                  # 词法分析器（区分 JS Token、绝对单元格、相对列名及 $1/$-1 行偏移）
│   │   ├── transpiler/             # 列级引用提取、稳定 ID 绑定、JS 转译、显示源码重建
│   │   ├── graph/                  # DependencyGraph (列订阅 + 行实例 DAG), 拓扑排序, 循环检测
│   │   ├── runtime/                # QuickJS-ng 沙箱包装, 行上下文绑定与 RangeView 宿主对象
│   │   └── builtins/               # 内置电子表格函数库（SUM/AVG/IF/VLOOKUP 等）
│   ├── sql/                        # ousia_sql（纯 C++20 只读 SQL 查询引擎）
│   │   ├── SqlQueryEngine.*        # 隔离 :memory: SQLite 连接、超时/行数限制、查询执行
│   │   ├── OusiaVTabModule.*       # sqlite3_module 虚拟表（将内存表格投影为只读关系表）
│   │   └── ReadOnlyAuthorizer.*    # sqlite3_set_authorizer 严格 SELECT 白名单与依赖表提取
│   ├── storage/                    # ousia_storage（SQLite 持久化）
│   │   ├── SqliteConnection.*      # RAII SQLite 封装与事务/Savepoint
│   │   ├── DocumentRepository.*    # 文档加载、增量保存、延迟加载
│   │   ├── SchemaMigrator.*        # DDL 初始化与版本迁移脚本
│   │   └── MediaStore.*            # SHA-256 去重 BLOB 资产存储
│   ├── io/                         # ousia_io（导入导出）
│   │   ├── CsvCodec.*
│   │   ├── JsonCodec.*
│   │   └── XlsxCodec.*
│   ├── app/                        # ousia_app（应用服务与命令层）
│   │   ├── DocumentSession.*
│   │   ├── CommandStack.*
│   │   ├── commands/               # 各类细粒度 Command 实现
│   │   └── RecalcCoordinator.*
│   └── ui/                         # ousia_ui（Qt 6 Widgets 界面）
│       ├── MainWindow.*
│       ├── SheetTabBar.*
│       ├── canvas/                 # CanvasView, CanvasScene, InteractionController
│       ├── items/                  # TableGraphicsItem, QueryTableItem, ChartGraphicsItem, Shape/Text/Image
│       ├── editors/                # InlineCellEditor, FormulaPopupEditor, PillTextObject
│       ├── inspector/              # Format/Organize/Document Inspector 面板
│       ├── dialogs/                # ScriptLibraryView (JS 函数库), SqlWorkbenchView (SQL 查询台)
│       └── theme/                  # 亮/暗主题调色板、图标资源（QRC）
└── tests/
    ├── core/                       # Catch2 模型与布局测试
    ├── formula/                    # Catch2 词法/转译/DAG/QuickJS 沙箱测试与 Fuzz 测试
    ├── sql/                        # Catch2 虚拟表投影、只读 Authorizer、超时拦截与联表查询测试
    ├── storage/                    # Catch2 SQLite 持久化、崩溃恢复与迁移测试
    └── ui/                         # Qt Test 画布交互与快捷键端到端测试
```

### 6.2 构建与第三方依赖策略
- **构建工具**：CMake 3.24+ + Ninja，启用 C++20 (`CMAKE_CXX_STANDARD 20`)，开启 `-Wall -Wextra`（MSVC `/W4`）。
- **依赖管理**：
  - `Qt 6.5+`（`Core`, `Gui`, `Widgets`, `Svg`, `PrintSupport`, `Test`）：系统安装或官方 SDK。
  - `SQLite 3`：直接内嵌官方 amalgamation（`sqlite3.c` / `sqlite3.h`），保证全平台版本、编译宏（如 `SQLITE_ENABLE_FTS5`, `SQLITE_THREADSAFE=1`, `SQLITE_ENABLE_JSON1`）100% 一致。
  - `QuickJS-ng`：通过 CMake `FetchContent` 或 submodule 静态链接，避免动态库分发问题。
  - `Catch2 v3`：仅测试目标引入。
