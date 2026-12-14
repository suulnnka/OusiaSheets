# 03. SQLite 存储与数据模型设计（Storage & Schema）

> **OusiaSheets** 采用 **SQLite 3 单文件数据库** 作为原生文档格式（扩展名 `.ousia`），将关系型数据库的 ACID 事务、局部读写、增量保存与电子表格的自由画布、多表模型深度融合。

---

## 1. `.ousia` 文件格式与连接规范

### 1.1 文件魔数与版本标识
为使操作系统与应用程序能快速识别合法的 OusiaSheets 文档并进行向前兼容演进，数据库头部固定设置如下元数据：

```sql
PRAGMA application_id = 0x4F534854; -- ASCII 'OSHT' (OusiaSheets)
PRAGMA user_version   = 3;          -- 当前 Schema 主版本号（3 = 固定的标题行）
PRAGMA encoding       = 'UTF-8';
PRAGMA page_size      = 4096;
```

### 1.2 运行时连接 PRAGMA 策略
打开 `.ousia` 文档时，`SqliteConnection` 立即执行以下初始化配置：

```sql
PRAGMA foreign_keys       = ON;      -- 强制级联删除与引用完整性
PRAGMA journal_mode       = WAL;     -- 读写并发、增量提交快、天然崩溃恢复
PRAGMA synchronous        = NORMAL;  -- WAL 模式下兼顾极高性能与断电安全
PRAGMA temp_store         = MEMORY;
PRAGMA cache_size         = -16384;  -- 16 MB 页缓存
PRAGMA busy_timeout       = 3000;    -- 3 秒锁等待，避免偶发外部只读工具冲突
```

> **为什么使用原生 SQLite C API 而非 `QSqlDatabase`？**  
> 直接封装 `sqlite3` C API（内嵌 amalgamation）可零拷贝绑定参数、精细掌控 `sqlite3_prepare_v2` 预处理语句缓存、`SAVEPOINT` 嵌套事务、`VACUUM INTO` 原子另存为、`sqlite3_wal_checkpoint_v2` 以及独立于 Qt 的 `ousia_storage` 静态库测试。

---

## 2. 核心设计：稳定行列 ID + 间隙排序键 + 稀疏存储

传统表格如果按 `(row_index, col_index)` 存储单元格，在 10 万行表格顶部插入 1 行时，必须重写 10 万行坐标，在 SQLite 中会引发灾难性写放大。OusiaSheets 采用三项关键存储设计彻底规避此问题：

1. **稳定行/列主键 ID（`row_id`, `col_id`）**：
   - 每一行、每一列在创建时分配不可变 64 位自增/雪花 ID。
   - `cells` 表的主键为 `(table_id, row_id, col_id)`。插入、删除或拖拽重排行/列时，**无需修改任何未改动单元格的主键或坐标**！
2. **间隙排序键（Gap-Buffered `order_key`）**：
   - `table_rows` 与 `table_cols` 使用 `order_key INTEGER` 决定视觉排列顺序，初始化步长为 `65536`（`0x10000`）。
   - 在两行之间插入新行时，新行 `order_key = (prev + next) / 2`，数据库仅需 **$O(1)$ 插入 1 条记录**；仅当相邻间隙收缩至 `<= 1` 时，才在事务内对该表 `table_rows` 执行一次顺序重编号（Rebalance）。
3. **稀疏单元格存储（Sparse Cells）**：
   - 空白且无自定义样式的单元格**不落库**；清空单元格内容与样式后直接 `DELETE` 该行记录，极大节省磁盘空间与加载时间。
4. **样式与格式内容寻址去重（Content-Addressed Deduplication）**：
   - `cell_styles` 与 `cell_formats` 基于规范化字段计算 `hash`（BLAKE3 / SHA-256）去重存储；一万个相同格式的货币单元格仅共享同一条 `style_id` 与 `format_id`。
5. **固定的标题行，与数据分开存放（Version 3）**：
   - 每张表格有且只有一行标题行：`table_rows` 里 `order_key` 最小的那一行，也就是第 0 行；没有标题列。
   - 标题行的单元格**不在 `cells` 里**，而是每列一格存在 `header_cells`（主键 `(table_id, col_id)`），带自己的样式与格式。`cells` 里只有数据行（含表尾行）的单元格。
   - 行号就是行的位置：标题行是 `0`，数据行从 `1` 开始。列公式只计算数据行，既不读作数据、也不改写标题行；标题行的文本是这一列的列名（公式与 SQL 列名都用它）。
   - 标题行不能删除、隐藏或移动；`order_key` 的间隙向最小键以下延续，所以补一行标题行不需要重排其余的行。

---

## 3. 实体关系图（ER Diagram）

```mermaid
erDiagram
    document_meta {
        TEXT key PK
        TEXT value
    }

    sheets {
        INTEGER id PK
        TEXT name
        INTEGER order_key
        TEXT bg_color
        INTEGER show_grid
        REAL zoom
        REAL scroll_x
        REAL scroll_y
    }

    canvas_objects {
        INTEGER id PK
        INTEGER sheet_id FK
        TEXT obj_type
        TEXT name
        REAL x
        REAL y
        REAL width
        REAL height
        REAL rotation
        INTEGER z_index
        INTEGER locked
        INTEGER visible
        TEXT payload_json
    }

    tables {
        INTEGER object_id PK,FK
        INTEGER footer_rows
        INTEGER freeze_header_rows
        INTEGER show_title
        INTEGER alternating_rows
        REAL default_row_height
        REAL default_col_width
        TEXT theme_json
        TEXT sort_rules_json
        TEXT filter_rules_json
    }

    table_rows {
        INTEGER id PK
        INTEGER table_id FK
        INTEGER order_key
        REAL height
        INTEGER hidden
        INTEGER filtered_out
        INTEGER default_style_id FK
    }

    table_cols {
        INTEGER id PK
        INTEGER table_id FK
        INTEGER order_key
        REAL width
        INTEGER hidden
        INTEGER default_style_id FK
        TEXT formula_source
        TEXT formula_ir_json
    }

    cells {
        INTEGER table_id PK,FK
        INTEGER row_id PK,FK
        INTEGER col_id PK,FK
        INTEGER value_type
        REAL num_value
        TEXT raw_text
        INTEGER cached_type
        REAL cached_num
        TEXT cached_text
        INTEGER error_code
        TEXT error_message
        INTEGER style_id FK
        INTEGER format_id FK
        TEXT control_json
    }

    header_cells {
        INTEGER table_id PK,FK
        INTEGER col_id PK,FK
        INTEGER value_type
        REAL num_value
        TEXT raw_text
        INTEGER style_id FK
        INTEGER format_id FK
    }

    merged_ranges {
        INTEGER id PK
        INTEGER table_id FK
        INTEGER start_row_id FK
        INTEGER start_col_id FK
        INTEGER end_row_id FK
        INTEGER end_col_id FK
    }

    cell_styles {
        INTEGER id PK
        TEXT hash UK
        TEXT style_json
    }

    cell_formats {
        INTEGER id PK
        TEXT hash UK
        TEXT format_kind
        TEXT options_json
    }

    charts {
        INTEGER object_id PK,FK
        TEXT chart_type
        TEXT title
        TEXT source_spec_json
        TEXT config_json
    }

    custom_functions {
        INTEGER id PK
        TEXT name UK
        TEXT code
        TEXT description
        INTEGER enabled
    }

    sql_queries {
        INTEGER id PK
        TEXT name UK
        TEXT sql_text
        TEXT description
        INTEGER auto_refresh
        INTEGER updated_at
    }

    query_tables {
        INTEGER object_id PK,FK
        INTEGER query_id FK
        TEXT sql_text
        INTEGER auto_refresh
        TEXT column_formats_json
        TEXT theme_json
        TEXT cached_result_json
        TEXT last_error
        INTEGER last_run_at
    }

    media_assets {
        TEXT sha256 PK
        TEXT mime_type
        INTEGER byte_size
        BLOB data
    }

    sheets ||--o{ canvas_objects : contains
    canvas_objects ||--o| tables : specializes
    canvas_objects ||--o| query_tables : specializes
    canvas_objects ||--o| charts : specializes
    sql_queries ||--o{ query_tables : backs
    tables ||--o{ table_rows : has
    tables ||--o{ table_cols : has
    tables ||--o{ cells : stores
    tables ||--o{ header_cells : titles
    tables ||--o{ merged_ranges : defines
    table_rows ||--o{ cells : locates
    table_cols ||--o{ cells : locates
    table_cols ||--o| header_cells : names
    cell_styles ||--o{ cells : styles
    cell_formats ||--o{ cells : formats
```

---

## 4. 完整 SQLite Schema DDL（Version 3）

```sql
-- ============================================================================
-- 1. 文档级元数据
-- ============================================================================
CREATE TABLE document_meta (
    key         TEXT PRIMARY KEY NOT NULL,
    value       TEXT NOT NULL
) WITHOUT ROWID;

-- 预置核心 key 示例:
-- 'doc_uuid', 'title', 'locale' ('zh_CN'), 'default_currency' ('CNY'),
-- 'recalc_mode' ('auto'|'manual'), 'js_timeout_ms' ('2000'), 'sql_timeout_ms' ('3000'),
-- 'created_at', 'updated_at', 'active_sheet_id'

-- ============================================================================
-- 2. 工作表（画布容器）
-- ============================================================================
CREATE TABLE sheets (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    name        TEXT    NOT NULL UNIQUE,
    order_key   INTEGER NOT NULL,
    bg_color    TEXT    NOT NULL DEFAULT '#F5F5F7',
    show_grid   INTEGER NOT NULL DEFAULT 0,
    zoom        REAL    NOT NULL DEFAULT 1.0,
    scroll_x    REAL    NOT NULL DEFAULT 0.0,
    scroll_y    REAL    NOT NULL DEFAULT 0.0,
    created_at  INTEGER NOT NULL,
    updated_at  INTEGER NOT NULL
);

CREATE INDEX idx_sheets_order ON sheets(order_key);

-- ============================================================================
-- 3. 画布对象基表（表格、只读 SQL 查询表、图表、文本框、形状、图片）
-- ============================================================================
CREATE TABLE canvas_objects (
    id           INTEGER PRIMARY KEY AUTOINCREMENT,
    sheet_id     INTEGER NOT NULL REFERENCES sheets(id) ON DELETE CASCADE,
    obj_type     TEXT    NOT NULL CHECK (obj_type IN ('table', 'query_table', 'chart', 'textbox', 'shape', 'image')),
    name         TEXT    NOT NULL,
    x            REAL    NOT NULL DEFAULT 0.0,
    y            REAL    NOT NULL DEFAULT 0.0,
    width        REAL    NOT NULL DEFAULT 300.0,
    height       REAL    NOT NULL DEFAULT 200.0,
    rotation     REAL    NOT NULL DEFAULT 0.0,
    z_index      INTEGER NOT NULL DEFAULT 0,
    locked       INTEGER NOT NULL DEFAULT 0,
    visible      INTEGER NOT NULL DEFAULT 1,
    -- 非表/图表对象（textbox 富文本、shape 矢量属性、image media_sha256 等）存入 payload_json
    payload_json TEXT    NOT NULL DEFAULT '{}',
    UNIQUE(sheet_id, name)
);

CREATE INDEX idx_canvas_objects_sheet ON canvas_objects(sheet_id, z_index);

-- ============================================================================
-- 4. 样式池与数据格式池（去重）
-- ============================================================================
CREATE TABLE cell_styles (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    hash        TEXT    NOT NULL UNIQUE,
    -- JSON 包含: fontFamily, fontSize, bold, italic, underline, strike,
    -- textColor, bgColor, hAlign, vAlign, wrapText, borders, padding
    style_json  TEXT    NOT NULL
);

CREATE TABLE cell_formats (
    id           INTEGER PRIMARY KEY AUTOINCREMENT,
    hash         TEXT    NOT NULL UNIQUE,
    format_kind  TEXT    NOT NULL CHECK (format_kind IN (
        'auto', 'number', 'currency', 'percent', 'date_time',
        'duration', 'text', 'checkbox', 'star_rating', 'slider', 'stepper', 'popup'
    )),
    -- JSON 包含: decimals, thousandsSep, currencyCode, datePattern,
    -- min, max, step, popupOptions 等
    options_json TEXT    NOT NULL DEFAULT '{}'
);

-- ============================================================================
-- 5. 表格扩展属性与行列维度
-- ============================================================================
-- 标题行固定为第 0 行（单元格在 header_cells 中），这里只有表尾行数
CREATE TABLE tables (
    object_id          INTEGER PRIMARY KEY REFERENCES canvas_objects(id) ON DELETE CASCADE,
    footer_rows        INTEGER NOT NULL DEFAULT 0 CHECK (footer_rows BETWEEN 0 AND 5),
    freeze_header_rows INTEGER NOT NULL DEFAULT 0,
    show_title         INTEGER NOT NULL DEFAULT 1,
    alternating_rows   INTEGER NOT NULL DEFAULT 1,
    default_row_height REAL    NOT NULL DEFAULT 26.0,
    default_col_width  REAL    NOT NULL DEFAULT 108.0,
    -- 表格外观（标题色、交替行色、外框线、网格线开关等）
    theme_json         TEXT    NOT NULL DEFAULT '{}',
    sort_rules_json    TEXT    NOT NULL DEFAULT '[]',
    filter_rules_json  TEXT    NOT NULL DEFAULT '[]'
);

CREATE TABLE table_rows (
    id               INTEGER PRIMARY KEY AUTOINCREMENT,
    table_id         INTEGER NOT NULL REFERENCES tables(object_id) ON DELETE CASCADE,
    order_key        INTEGER NOT NULL,
    height           REAL    NOT NULL DEFAULT 26.0,
    hidden           INTEGER NOT NULL DEFAULT 0,
    filtered_out     INTEGER NOT NULL DEFAULT 0,
    default_style_id INTEGER REFERENCES cell_styles(id) ON DELETE SET NULL
);

CREATE INDEX idx_table_rows_order ON table_rows(table_id, order_key);

CREATE TABLE table_cols (
    id               INTEGER PRIMARY KEY AUTOINCREMENT,
    table_id         INTEGER NOT NULL REFERENCES tables(object_id) ON DELETE CASCADE,
    order_key        INTEGER NOT NULL,
    width            REAL    NOT NULL DEFAULT 108.0,
    hidden           INTEGER NOT NULL DEFAULT 0,
    default_style_id INTEGER REFERENCES cell_styles(id) ON DELETE SET NULL,

    -- 列级公式定义与结构化引用 IR（不允许单格公式；NULL 表示普通数据列，非 NULL 表示公式列）
    formula_source   TEXT,            -- 人类可读列公式文本，如 '= (余额$1 ?? 0) + 收入 - 支出'
    formula_ir_json  TEXT             -- 列级结构化引用绑定（保存目标 table_id/row_id/col_id 与 row_delta）
);

CREATE INDEX idx_table_cols_order ON table_cols(table_id, order_key);
-- 便于快速扫描公式列以重建内存 DAG
CREATE INDEX idx_table_cols_formula ON table_cols(table_id) WHERE formula_source IS NOT NULL;

-- ============================================================================
-- 6. 稀疏单元格表
-- ============================================================================
-- value_type / cached_type 枚举:
--   0 = Empty, 1 = Number, 2 = String, 3 = Boolean,
--   4 = DateTime(ms), 5 = Duration(ms), 6 = Computed(公式列数据行缓存), 7 = Error, 8 = JsonObject/Array
-- 说明: 单元格本身不持有公式定义；公式列的数据行仅在此表缓存求值结果（cached_* / error_*）及可选样式覆盖
--       标题行（第 0 行）的单元格不在此表，见下一节的 header_cells
CREATE TABLE cells (
    table_id        INTEGER NOT NULL REFERENCES tables(object_id) ON DELETE CASCADE,
    row_id          INTEGER NOT NULL REFERENCES table_rows(id)    ON DELETE CASCADE,
    col_id          INTEGER NOT NULL REFERENCES table_cols(id)    ON DELETE CASCADE,

    value_type      INTEGER NOT NULL DEFAULT 0,
    num_value       REAL,             -- Number / Boolean(0/1) / DateTime / Duration
    raw_text        TEXT,             -- String 原文或用户原始输入文本

    -- 公式列求值结果缓存（打开文档即可立即秒开渲染，无需等待全量重算）
    cached_type     INTEGER NOT NULL DEFAULT 0,
    cached_num      REAL,
    cached_text     TEXT,
    error_code      INTEGER NOT NULL DEFAULT 0,
    error_message   TEXT,

    style_id        INTEGER REFERENCES cell_styles(id)  ON DELETE SET NULL,
    format_id       INTEGER REFERENCES cell_formats(id) ON DELETE SET NULL,
    control_json    TEXT,             -- 单元格级特殊控件覆写（如弹窗当前选项列表）
    updated_at      INTEGER NOT NULL DEFAULT 0,

    PRIMARY KEY (table_id, row_id, col_id)
) WITHOUT ROWID;

-- ============================================================================
-- 6a. 标题行（第 0 行）的单元格：每列一格，与数据分表存放；值列与 cells 的字面值相同
-- ============================================================================
CREATE TABLE header_cells (
    table_id      INTEGER NOT NULL REFERENCES tables(object_id) ON DELETE CASCADE,
    col_id        INTEGER NOT NULL REFERENCES table_cols(id)    ON DELETE CASCADE,
    value_type    INTEGER NOT NULL DEFAULT 0,   -- 同 cells.value_type，恒为字面值
    num_value     REAL,
    raw_text      TEXT,
    error_code    INTEGER NOT NULL DEFAULT 0,
    error_message TEXT,
    style_id      INTEGER REFERENCES cell_styles(id)  ON DELETE SET NULL,
    format_id     INTEGER REFERENCES cell_formats(id) ON DELETE SET NULL,
    control_json  TEXT,
    updated_at    INTEGER NOT NULL DEFAULT 0,

    PRIMARY KEY (table_id, col_id)
) WITHOUT ROWID;

-- ============================================================================
-- 7. 合并单元格与条件高亮规则
-- ============================================================================
CREATE TABLE merged_ranges (
    id           INTEGER PRIMARY KEY AUTOINCREMENT,
    table_id     INTEGER NOT NULL REFERENCES tables(object_id) ON DELETE CASCADE,
    start_row_id INTEGER NOT NULL REFERENCES table_rows(id)    ON DELETE CASCADE,
    start_col_id INTEGER NOT NULL REFERENCES table_cols(id)    ON DELETE CASCADE,
    end_row_id   INTEGER NOT NULL REFERENCES table_rows(id)    ON DELETE CASCADE,
    end_col_id   INTEGER NOT NULL REFERENCES table_cols(id)    ON DELETE CASCADE
);

CREATE INDEX idx_merged_ranges_table ON merged_ranges(table_id);

CREATE TABLE conditional_rules (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    table_id    INTEGER NOT NULL REFERENCES tables(object_id) ON DELETE CASCADE,
    scope_json  TEXT    NOT NULL,     -- 作用的行列/区域 ID 列表
    priority    INTEGER NOT NULL DEFAULT 0,
    rule_kind   TEXT    NOT NULL,     -- 'gt'|'lt'|'between'|'contains'|'js_expr'
    rule_expr   TEXT    NOT NULL,
    style_id    INTEGER NOT NULL REFERENCES cell_styles(id) ON DELETE RESTRICT,
    enabled     INTEGER NOT NULL DEFAULT 1
);

-- ============================================================================
-- 8. 图表对象扩展表
-- ============================================================================
CREATE TABLE charts (
    object_id        INTEGER PRIMARY KEY REFERENCES canvas_objects(id) ON DELETE CASCADE,
    chart_type       TEXT NOT NULL CHECK (chart_type IN (
        'bar', 'column', 'stacked_column', 'line', 'area', 'pie', 'donut', 'scatter'
    )),
    title            TEXT NOT NULL DEFAULT '',
    -- 使用稳定 table_id / row_id / col_id 描述绑定数据源区域
    source_spec_json TEXT NOT NULL DEFAULT '{}',
    -- 坐标轴、图例、配色板、数据标签配置
    config_json      TEXT NOT NULL DEFAULT '{}'
);

-- ============================================================================
-- 9. 用户自定义 JS 函数模块
-- ============================================================================
CREATE TABLE custom_functions (
    id          INTEGER PRIMARY KEY AUTOINCREMENT,
    name        TEXT    NOT NULL UNIQUE, -- 模块或函数名
    code        TEXT    NOT NULL,        -- ES Module 源码
    description TEXT    NOT NULL DEFAULT '',
    enabled     INTEGER NOT NULL DEFAULT 1,
    updated_at  INTEGER NOT NULL
);

-- ============================================================================
-- 10. 只读 SQL 查询与画布查询结果表
-- ============================================================================
CREATE TABLE sql_queries (
    id           INTEGER PRIMARY KEY AUTOINCREMENT,
    name         TEXT    NOT NULL UNIQUE, -- 已保存查询名称
    sql_text     TEXT    NOT NULL,        -- 仅允许只读 SELECT / WITH 语句
    description  TEXT    NOT NULL DEFAULT '',
    auto_refresh INTEGER NOT NULL DEFAULT 1,
    updated_at   INTEGER NOT NULL
);

CREATE TABLE query_tables (
    object_id           INTEGER PRIMARY KEY REFERENCES canvas_objects(id) ON DELETE CASCADE,
    query_id            INTEGER REFERENCES sql_queries(id) ON DELETE SET NULL,
    -- 支持绑定已保存查询，也支持画布查询表独立持有 SQL 语句
    sql_text            TEXT    NOT NULL,
    auto_refresh        INTEGER NOT NULL DEFAULT 1,
    show_title          INTEGER NOT NULL DEFAULT 1,
    alternating_rows    INTEGER NOT NULL DEFAULT 1,
    -- 按列名配置数值/货币/日期显示格式及列宽
    column_formats_json TEXT    NOT NULL DEFAULT '{}',
    theme_json          TEXT    NOT NULL DEFAULT '{}',
    -- 最近一次求值结果缓存（含 columns 与 rows），保证打开文档秒开首屏渲染
    cached_result_json  TEXT    NOT NULL DEFAULT '{"columns":[],"rows":[]}',
    last_error          TEXT,
    last_run_at         INTEGER NOT NULL DEFAULT 0
);

-- ============================================================================
-- 11. 内嵌媒体资产（SHA-256 去重）
-- ============================================================================
CREATE TABLE media_assets (
    sha256     TEXT    PRIMARY KEY NOT NULL,
    mime_type  TEXT    NOT NULL,
    byte_size  INTEGER NOT NULL,
    width      INTEGER,
    height     INTEGER,
    data       BLOB    NOT NULL
) WITHOUT ROWID;
```

---

## 5. 加载、增量保存、自动保存与崩溃恢复策略

### 5.1 分阶段快速加载（Lazy & Instant Open）
打开一个 `.ousia` 文件时，不需要阻塞加载所有工作表的全部数据：
1. **阶段 1（< 30ms）**：读取 `document_meta`、`sheets`、全部 `custom_functions`、以及 `cell_styles`/`cell_formats` 池。
2. **阶段 2（< 100ms）**：加载当前激活工作表（`active_sheet_id`）的全部 `canvas_objects`、`tables`、`table_rows`、`table_cols`、`cells`（含 `cached_*` 结果）与 `charts`，**立即渲染出完整首屏画面**。
3. **阶段 3（后台异步）**：预加载其余工作表的元结构、公式列定义（`table_cols WHERE formula_source IS NOT NULL`）与相关行数据，在后台重建跨表依赖图（DAG）。

### 5.2 增量保存与 WAL 实时落盘
- **默认“持续自动保存（Autosave）”模式（类 Apple Numbers）**：
  - 每次用户完成一个命令（`CommandStack::pushAndExecute`），在单个 `BEGIN IMMEDIATE ... COMMIT` 事务内仅写入本次变更的几行增量 SQL（通常耗时 < 0.5ms）。
  - 写入先进 WAL 日志，后台每隔 10 秒或 WAL 超过 4MB 时执行一次 `PRAGMA wal_checkpoint(PASSIVE)`。
  - 若进程崩溃或断电，下次打开同一 `.ousia` 文件时 SQLite 自动重放 WAL，零数据丢失。
- **“另存为 / 归档压缩”机制**：
  - 用户点击“另存为”或“导出干净副本”时，执行 SQLite 原生 `VACUUM INTO ?`，同步完成孤立样式垃圾回收、碎片整理与单文件归档（不含 `-wal` / `-shm` 附属文件）。
  - 关闭文档时执行 `PRAGMA wal_checkpoint(TRUNCATE)`，确保磁盘上最终只留下清爽的单个 `.ousia` 文件。

### 5.3 撤销/重做与持久化协同
- 当前会话的 `CommandStack` 驻留内存（默认深度 200 步），每次 `undo()` 或 `redo()` 与正常 `execute()` 一样，将其反向增量作为一次标准 SQLite 事务落盘，从而保证**内存态与磁盘态永远严格一致**。
- 可选里程碑扩展（M5）：在文档内增加 `snapshots` 表，允许用户手动打“版本快照”并一键回溯历史版本。

---

## 6. 外部 SQL 互操作能力（附加红利）

得益于清晰的 SQLite Schema，用户或外部脚本（Python / `sqlite3` CLI / DuckDB）可直接以只读模式打开 `.ousia` 文件读取数据。为进一步降低查询门槛，可在文档初始化时自动创建只读便捷视图 `v_cells_readable`：

```sql
CREATE VIEW v_cells_readable AS
SELECT
    s.name                              AS sheet_name,
    co.name                             AS table_name,
    r.order_key                         AS row_order,
    c.order_key                         AS col_order,
    hc.raw_text                         AS col_title,   -- 该列在标题行里的名字
    ce.value_type,
    COALESCE(ce.cached_text, ce.raw_text, CAST(ce.cached_num AS TEXT), CAST(ce.num_value AS TEXT)) AS display_value,
    c.formula_source                    AS col_formula_source
FROM cells ce
JOIN tables t          ON t.object_id = ce.table_id
JOIN canvas_objects co ON co.id       = t.object_id
JOIN sheets s          ON s.id        = co.sheet_id
JOIN table_rows r      ON r.id        = ce.row_id
JOIN table_cols c      ON c.id        = ce.col_id
LEFT JOIN header_cells hc ON hc.table_id = ce.table_id AND hc.col_id = ce.col_id;
```

视图只列出数据行的单元格（`cells` 表里没有标题行）；要看各列的标题，直接查 `header_cells`。```

---

## 7. Schema 版本演进与迁移机制（`SchemaMigrator`）

- 每次打开文件前先检查 `PRAGMA application_id` 与 `PRAGMA user_version`：
  - 若 `user_version > APP_SUPPORTED_SCHEMA_VERSION`：拒绝以写入模式打开，提示用户升级 OusiaSheets（保护高版本数据不被破坏）。
  - 若 `user_version < APP_SUPPORTED_SCHEMA_VERSION`：先在同目录备份 `filename.ousia.bak`，随后在单个事务内顺序执行下表的迁移步骤，最后更新 `PRAGMA user_version`。任何一步失败都整体回滚，文件保持原样。
- 每次升级迁移均配套回归测试用例，确保旧版本 `.ousia` 样例文件可无损升级。

当前登记的迁移步骤（`SchemaMigrator::migrationSteps()`）：

| 步骤 | 做了什么 | 留给界面的记录 |
| --- | --- | --- |
| `migrate_v0_to_v1` | 没有版本号的旧文件补齐第 1 版的表。 | — |
| `migrate_v1_to_v2` | 公式从单元格移到列（`table_cols.formula_source` / `formula_ir_json`）。列公式是整列一份，第 1 版的单格公式没有对应物：每个单格公式保留最后一次算出的结果，变成静态数值；从未算出结果的变为空。 | `document_meta` 的 `migrated_cell_formulas` = 转成数值的单格公式个数。 |
| `migrate_v2_to_v3` | 标题带变成固定的标题行，见下。 | 总是写 `document_meta` 的 `migrated_table_header` = `{"addedHeaders": 补了标题行的表数, "convertedRows": 变成数据行的标题行数}`：第 2 版的每张表都有标题列，升级后样子都变了，所以界面每次都提示一次。 |

`migrate_v2_to_v3` 对每张表：

- 原有 `header_rows` 行标题行里，**最后一行**（紧挨数据、写着列名的那一行）成为标题行：它的单元格从 `cells` 移到 `header_cells`，这一行排到表格最前面，成为第 0 行。它上面的其余标题行变成数据行，内容原样保留，排在标题行之后、原数据行之前。
- 没有 `header_rows`，或者表里一行都没有的，在最前面补一行空的标题行（新行 id 取文档里最大的 id 加一，不会和已有的 id 冲突）。
- 伸出标题行的合并单元格（标题行与数据行之间的合并）被删除；标题行内部的横向合并、数据行之间的合并保留。
- 原来的标题列（`header_cols`）变成普通数据列，里面的内容不变。
- `tables` 删除 `header_rows`、`header_cols`、`freeze_header_cols` 三列。

迁移之后的行号可能与以前不同（标题行是第 0 行，数据行从 1 开始）。列公式在文件里按稳定的 `row_id` 绑定，引用仍然落在原来那一行上；公式的显示文本在打开文档时按新的位置重新生成。
