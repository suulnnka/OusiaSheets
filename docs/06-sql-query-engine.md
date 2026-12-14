# 06. SQL 查询引擎设计（SQL Query Engine）

> 本文档定义 **OusiaSheets** 的只读 **SQL 查询能力** 架构与规范。  
> **核心边界原则**：**表格公式仅支持列级 JS 混合公式（不允许单格公式，也不支持在公式内编写 SQL）**；SQL 仅作为**独立的只读查询引擎**，面向文档中的表格执行结构化查询、跨表关联、分组聚合与视图投射。

---

## 1. 定位与职责边界：JS 列公式 vs SQL 查询

两者在 OusiaSheets 中分工明确、互不替代、自然协同：

| 维度 | 列级 JS 混合公式（`ousia_formula`） | SQL 只读查询（`ousia_sql`） |
| --- | --- | --- |
| 作用域 | **单个表格的整列**（列级属性 `= ...`，对该列全部数据行生效，支持 `列名` 相对同行、`列名$1`/`列名$-1` 上下行及单元格名绝对坐标） | **整表 / 跨表数据集**（`SELECT ...` / `WITH ...`） |
| 擅长场景 | 行内派生列、逐行累计与环比（`$1`/`$-1`）、字符串/正则/JSON 处理、条件分支、自定义算法 | 多表 `JOIN`、多维 `GROUP BY` 聚合、透视汇总、复杂过滤排序、窗口函数（`OVER`）、递归 `CTE` |
| 写能力 | 仅写入所属公式列各数据行的计算结果 | **严格只读**（禁止 `INSERT` / `UPDATE` / `DELETE` / `DDL`） |
| 结果形态 | 每行输出标量值 / 日期 / 布尔 / JSON | 二维关系结果集（可在工作台预览，或绑定为画布上的只读 **SQL 查询结果表**） |
| 互相联动 | 普通表格的列级 JS 公式**可直接引用 SQL 查询结果表的绝对单元格/区域或整列** | SQL 查询**自动读取源表公式列的最新求值缓存结果** |

### 端到端数据流闭环

```mermaid
flowchart LR
    T1["普通表 A（原始数据列 + JS 公式列）"] --> SQL["SQL 只读查询引擎<br/>(Virtual Table + SELECT/JOIN/GROUP BY)"]
    T2["普通表 B（维表/税率表）"] --> SQL
    SQL --> QT["画布只读 SQL 查询结果表<br/>(Query Table)"]
    QT --> Chart["矢量图表 (Chart)"]
    QT --> T3["汇总表（JS 公式列引用 QT::B2:B10 / QT::[销售额]）"]
    SQL --> WB["SQL 查询工作台预览 / CSV 导出"]
```

---

## 2. 两种用户使用形态

### 2.1 SQL 查询工作台（SQL Query Workbench）
- 入口：顶部工作表标签栏或工具栏的 `SQL 查询` 面板/独立标签页（与 `JS 函数库` 并列）。
- 核心界面组成：
  1. **左侧 Schema 浏览器**：列出当前文档所有工作表与表格的可查询表名、列头名称及推断裂型，双击表名/列名直接插入到编辑器光标处；下方列出已保存的命名查询（`Saved Queries`）。
  2. **中间 SQL 编辑器**：SQL 语法高亮、表名与列名自动补全、格式化、`运行（Cmd/Ctrl+Enter）`、查看 `EXPLAIN QUERY PLAN`。
  3. **底部结果表格**：虚拟滚动分页预览查询结果，显示返回行数与耗时（如 `128 rows · 3.4 ms`），支持一键操作：
     - **「生成画布查询表」**：在指定工作表画布上创建一张实时联动的只读 **SQL 查询结果表**；
     - **「复制为静态普通表」**：将当前查询结果固化为一张可自由编辑的普通表格；
     - **「导出为 CSV / JSON」**。

### 2.2 画布上的「SQL 查询结果表（Query Table）」
- 作为画布上的一等对象（`canvas_objects.obj_type = 'query_table'`），与普通表格自由并排摆放，支持智能对齐线、表格标题、列宽/行高、数字/货币/日期格式化、条件高亮与斑马纹样式。
- **只读保护**：
  - 所有结果单元格**不可直接手改，也不可为列设置公式**（左上角带专属 `SQL` 徽标与刷新按钮）；
  - 双击左上角 `SQL` 徽标或在右侧检查器点击「编辑查询」，可修改绑定的 SQL 语句；
  - 当源表数据（或源表 JS 公式列计算结果）变化时，支持**自动刷新（默认）**或**手动刷新**。
- **下游可引用**：
  - 可直接作为矢量图表（柱状图、折线图、饼图等）的数据源；
  - 普通表的 JS 列公式可通过 `查询表名::B2`（绝对单元格）、`查询表名::B2:B20` 或 `查询表名::[销售额]`（整列区域）引用其结果，实现复杂分析流水线。

---

## 3. 核心架构：隔离内存 SQLite + 虚拟表投影（Virtual Table）

为什么**不直接**让用户的 SQL 去查底层 `.ousia` 文件中的物理表（如 `cells`、`table_rows`）？
1. **易用性问题**：物理存储为了支持稀疏矩阵与 $O(1)$ 行列插入采用了 EAV 模型 `(table_id, row_id, col_id)`，用户无法直接写出 `SELECT 部门, SUM(金额) FROM "报销表"`。
2. **安全性与隔离性**：直接暴露 `.ousia` 物理表存在误查元数据表、锁竞争或破坏内部 Schema 的风险。
3. **实时性问题**：内存 `DocumentModel` 中可能包含尚未 Checkpoint 的刚算完的 JS 公式值或拖拽预览态。

因此，`ousia_sql` 采用 **“独立只读 `:memory:` SQLite 查询实例 + 自定义虚拟表模块（`OusiaVTabModule`）”** 架构：

```mermaid
flowchart TB
    subgraph Model["内存 DocumentModel（或不可变只读快照）"]
        Tables["各 Sheet 中的普通表格与最新有效单元格值"]
    end

    subgraph SqlEngine["ousia_sql 隔离查询运行时 (独立 :memory: SQLite 连接)"]
        Auth["sqlite3_set_authorizer<br/>(严格仅允许 SELECT / READ)"]
        Prog["sqlite3_progress_handler<br/>(超时中断 + epoch 取消)"]
        VTab["OusiaVTabModule (sqlite3_module)<br/>将文档表格动态映射为标准 SQL 二维表"]
        Planner["SQLite 原生查询优化器<br/>(JOIN / GROUP BY / CTE / Window / JSON1)"]
    end

    Tables -->|"零拷贝只读快照视图"| VTab
    Planner --> VTab
    Auth -.->|"编译期拦截任何写操作"| Planner
    Prog -.->|"运行期每 1000 VM 指令检查超时"| Planner
```

### 3.1 虚拟表名与列名映射规则

每次构建或更新查询上下文快照时，`OusiaVTabModule` 自动将文档中所有普通表格（及非循环依赖的已物化查询表）注册为只读虚拟表：

1. **表名映射**：
   - 同工作表内可直接用表格名称引用，例如 `"月度汇总"`（含空格、中文或特殊字符时遵循标准 SQL 双引号引用）。
   - 若文档内多个工作表存在同名表格，或显式跨工作表查询，使用完整限定名 `"工作表名::表格名"`（例如 `"2026明细::收入表"`）；当文档内表名全局唯一时，同时注册短别名 `"收入表"` 方便书写。
2. **列名映射**：
   - 取表格**标题行（第 0 行）**的文本作为 SQL 列名（例如 `月份`、`收入`、`支出`）；每张表固定有且只有这一行标题行，没有标题列。
   - 若某列标题为空，回退为列字母（`A`, `B`, `C`, ...）；若存在重复列标题，自动追加序号后缀消歧（如 `金额`, `金额_2`），同时支持按 `_col_A`、`_col_B` 稳定引用。
   - **默认数据行范围**：虚拟表自动排除**标题行**（第 0 行）与**表尾行**（`footer_rows`），且默认包含隐藏行（或可通过虚拟表后缀视图如 `"收入表$visible"` 仅查当前未筛选隐藏的可见行），同时自动附加隐藏列 `_row_index`——它就是表格里的行号（数据行从 `1` 开始），与 `rowid` 相同，`WHERE rowid = 1` 即第一条数据行，便于排序定位。
3. **单元格值到 SQLite 类型的映射**：

| 单元格有效值类型 | SQLite 返回类型 | 说明 |
| --- | --- | --- |
| `Empty` | `SQLITE_NULL` | 空单元格映射为 `NULL` |
| `Number` | `SQLITE_FLOAT` / `SQLITE_INTEGER` | 若为精确 64 位整数则返回 `INTEGER`，否则 `REAL` |
| `String` | `SQLITE_TEXT` | UTF-8 字符串 |
| `Boolean`（复选框） | `SQLITE_INTEGER` (`1` / `0`) | 方便 `WHERE 已完成 = 1` 与 `SUM(已完成)` 计数 |
| `DateTime` | `SQLITE_TEXT`（ISO-8601 `YYYY-MM-DD HH:MM:SS`） | 原生兼容 SQLite `date()` / `strftime()` / 字符串区间比较 |
| `Duration` | `SQLITE_FLOAT`（秒数或毫秒数） | 便于数值聚合 |
| `Computed`（公式列数据行） | **取最新求值缓存值（`cached_*`）** | 若该行公式处于错误态，返回 `SQLITE_NULL`（同时在查询元信息中给出警告提示） |
| `JsonObject/Array` | `SQLITE_TEXT`（JSON 字符串） | 可直接配合 SQLite 内置 `json_extract()` / `json_each()` 查询！ |

### 3.2 示例 SQL 查询

```sql
-- 示例 1：跨表关联 + 汇总统计
SELECT
    s."产品分类"                          AS 分类,
    COUNT(*)                              AS 订单数,
    SUM(s."单价" * s."数量")               AS 税前总额,
    ROUND(SUM(s."单价" * s."数量") * (1 + t."税率"), 2) AS 含税总额
FROM "销售明细" AS s
CROSS JOIN "税率配置" AS t
WHERE s."已结算" = 1
GROUP BY s."产品分类"
HAVING 税前总额 > 5000
ORDER BY 含税总额 DESC;

-- 示例 2：窗口函数计算累计收入与环比增长
WITH monthly AS (
    SELECT "月份", "收入", "支出", ("收入" - "支出") AS 净额
    FROM "月度汇总"
)
SELECT
    "月份",
    净额,
    SUM(净额) OVER (ORDER BY rowid) AS 累计净额,
    净额 - LAG(净额) OVER (ORDER BY rowid) AS 环比变化
FROM monthly;
```

---

## 4. 依赖追踪、增量刷新与防循环机制

为了使「普通表（JS 公式列）↔ SQL 查询结果表 ↔ 下游表（JS 公式列）/ 图表」完全一致且不死循环，将 **SQL 查询结果表** 纳入统一的全局计算图 `DependencyGraph`：

1. **自动提取上游表依赖**：
   - 编译 SQL 语句时，通过 `sqlite3_set_authorizer` 回调中的 `SQLITE_READ` 事件，**无需自己手写 SQL 解析器**即可 100% 精准收集该 SQL 实际访问了哪些虚拟表（`sourceTableIds`）以及哪些列！
2. **表级 DAG 边与循环检测**：
   - 在 `DependencyGraph` 中建立 `SourceTable -> QueryTable` 的表级依赖边；
   - 若某普通表 `T1` 的 JS 公式列引用了查询表 `QT1`，而 `QT1` 的 SQL 又 `FROM T1`，全局 DAG 拓扑排序将立即检测到环路，将 `QT1` 置为 `#SQL_CYCLE!` 错误状态并中止刷新。
3. **重算顺序与异步执行**：
   - 当源表发生变更时，先完成源表自身的 JS 公式列拓扑重算，再触发依赖该源表的 `QueryTable` 刷新；
   - 若单次 SQL 查询预估较重或耗时超过主线程 12ms 预算，自动将不可变快照移交 **SQL Query Worker 线程**异步执行（与 Formula Worker 共享统一的 `calcEpoch` 取消机制）；
   - `QueryTable` 刷新产出新结果矩阵后，再触发引用该 `QueryTable` 的图表重绘与下游 JS 公式列增量重算。

---

## 5. 只读安全沙箱与资源配额

虽然查询运行在独立的 `:memory:` SQLite 连接上，仍执行多层纵深防御（Defense in Depth）：

1. **Authorizer 严格白名单**：
   - 注册 `sqlite3_set_authorizer`，仅放行 `SQLITE_SELECT`、`SQLITE_READ`、`SQLITE_FUNCTION`（同时禁用 `load_extension`、`sqlite_version` 之外的危险函数）；
   - 任何 `INSERT` / `UPDATE` / `DELETE` / `CREATE` / `DROP` / `ALTER` / `ATTACH` / `DETACH` / `PRAGMA` / `TRANSACTION` 语句在编译期即被拒绝并返回 `SQL_FORBIDDEN_WRITE` 错误提示（提示“SQL 仅支持只读查询”）。
2. **超时与取消中断**：
   - 通过 `sqlite3_progress_handler(db, 1000, callback, ctx)` 每 1,000 条 SQLite 虚拟机指令检查一次运行耗时与 `calcEpoch` 取消标记；
   - 默认超时 `sql_timeout_ms = 3000`（可在文稿检查器配置），超时返回 `SQLITE_INTERRUPT` -> 映射为 `SQL_TIMEOUT`。
3. **结果集行数与内存上限**：
   - 默认单次查询最大返回行数 `max_rows = 50000`（超出截断并提示 `Truncated at 50,000 rows`），防止 `CROSS JOIN` 意外炸内存；
   - 通过 `sqlite3_db_config` / `PRAGMA max_page_count` 限制临时排序表内存占用（上限 `64 MB`）。

### 统一 SQL 错误码

| 错误码 | 展示标签 | 说明 |
| --- | --- | --- |
| `SQL_SYNTAX` | `语法错误` | SQL 词法或语法错误（附 SQLite 原生错误偏移位置） |
| `SQL_FORBIDDEN_WRITE` | `仅支持只读查询` | 尝试执行写操作、DDL、PRAGMA 或 ATTACH |
| `SQL_NO_SUCH_TABLE` | `表或列不存在` | 引用的表格被重命名/删除，或列名不匹配 |
| `SQL_CYCLE` | `#SQL_CYCLE!` | 查询表与普通表 JS 公式之间存在循环依赖 |
| `SQL_TIMEOUT` | `查询超时` | 执行耗时超过 `sql_timeout_ms` 阈值被安全中断 |
| `SQL_ROW_LIMIT` | `结果已截断` | 结果超过最大行数限制（作为警告展示前 N 行） |
