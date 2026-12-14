# 04. JS 公式引擎设计（JS Formula Engine）

> **OusiaSheets** 的核心技术特色在于将 **结构化的列级公式模型** 与 **现代 JavaScript（ES2023+）的全部表达能力** 深度融合。本文档详细定义列级公式约束、引用语法规范、词法/转译管线、运行时对象模型、DAG 依赖图、结构变更引用重写以及 QuickJS-ng 安全沙箱。
>
> **核心边界原则**：
> 1. **不允许单格公式，公式均为列的属性（Column-Level Formulas）**：计算规则统一定义在表格的列上，对该列所有数据行生效，消除传统电子表格“同一列里混杂不同公式、漏拖填充、误改单格公式”的结构性隐患。
> 2. **与 SQL 查询的职责边界**：列公式仅支持 JS 混合公式，**不支持在公式内编写 SQL**；跨表 `JOIN` / `GROUP BY` / 窗口函数等集合查询请使用独立的只读 SQL 查询引擎（见 [06. SQL 查询引擎设计](06-sql-query-engine.md)）。同时，普通表的列公式可以像引用普通表一样直接引用画布上的**只读 SQL 查询结果表**（例如 `= 部门汇总SQL::B2:B10.sum()`）。

---

## 1. JS 运行时选型：QuickJS-ng vs Qt `QJSEngine`

| 对比维度 | QuickJS-ng（推荐选型） | Qt 6 `QJSEngine` |
| --- | --- | --- |
| ES 标准支持 | 完整 ES2023+（可选链 `?.`、空值合并 `??`、`Array.prototype.at`、ES Modules） | ES7 为主，部分新特性支持滞后 |
| 死循环超时中断 | 原生 `JS_SetInterruptHandler`，可微秒级精准中止并支持 `epoch` 取消 | 仅支持 `setInterrupted(true)`，集成在主控线程粒度较粗 |
| 内存与栈上限 | 原生 `JS_SetMemoryLimit` / `JS_SetMaxStackSize`，防止 OOM 拖垮主进程 | 缺乏单引擎细粒度内存硬上限 |
| 框架解耦与线程 | 纯 C 实现、零 Qt 依赖，多线程各自独立 `JSRuntime` 无锁隔离 | 强绑定 `Qt6::Qml` 模块与 `QObject` 体系 |
| 体积与启动 | 静态链接 < 500 KB，创建新 `JSContext` < 0.2 ms | 需携带整个 `Qt6Qml` 动态库 |

**结论**：采用 **QuickJS-ng** 作为 `ousia_formula` 底层嵌入式沙箱，确保内核纯净、安全可控且具备现代 JS 语法体验。

---

## 2. 列级公式模型与混合语法规范

所有公式以 `=` 开头，支持**单表达式模式**与**多语句代码块模式**。

### 2.1 列级公式模型（核心约束）

1. **公式归属于列，禁止单格公式**：
   - 表格中的每一列（`table_cols`）分为两种形态：
     - **普通数据列（`formula_source IS NULL`）**：该列数据行的单元格存放用户手动输入的值或交互控件（复选框、滑块、弹出菜单等）。
     - **公式列（`formula_source IS NOT NULL`）**：该列持有一份统一的列级 JS 公式，引擎自动对该列的**全部正文数据行**逐行求值。
   - **不允许在单个单元格上独立定义或覆写公式**；公式列的数据行单元格为只读计算结果，无法手动填值覆盖。
   - 新增数据行时，所有公式列自动按列公式计算新行结果，无需拖拽自动填充。
2. **标题行与表尾行边界**：
   - **标题行（Header Row）**：每张表格固定有且只有一行标题行，就是**第 0 行**；没有标题列。它保留各列的标题文本（如 `单价`、`余额`），内容与数据分开存放（`header_cells`）。列公式只对数据行逐行求值，**既不计算标题行，也不改写它**；用户可正常编辑标题文本。公式可以读它：标题文本直接就是列名（`= 单价 * 数量`），也可以用单元格名读标题本身（`= B0`）。
   - **表尾行（Footer Rows）**：不参与列公式求值，且同样不允许编写单格公式（可放置静态标签/值，或使用列级表尾汇总统计；复杂汇总可使用独立汇总表的公式列或 SQL 查询结果表）。

### 2.2 引用语法规范：绝对单元格 vs 相对列 vs 行偏移

OusiaSheets 彻底抛弃传统电子表格繁琐的 `$A$1` / `A$1` / `$A1` 混合锁定符，通过**引用形态本身**直接区分绝对坐标与相对坐标：

| 引用类型 | 语法示例 | 坐标语义与返回值 |
| --- | --- | --- |
| **本表单元格名** | `B1`、`AA10`、`B0` | **绝对坐标**：无论当前计算到哪一行，始终固定读取该单元格的标量值。行号就是行的位置——标题行是 `0`（`B0` 读 B 列的标题），数据行从 `1` 开始（`B1` 是 B 列第一条数据行） |
| **跨表单元格名** | `税率表::B2`、`'2026 参数'::C1`、`明细页::参数表::B2` | **绝对坐标**：固定读取目标表（或目标工作表::目标表）的指定单元格标量值 |
| **本表列名（当前行）** | `A`、`B`、`单价`、`[含空格 列名]` | **相对坐标（当前行）**：读取当前正在计算的数据行与该列交叉的单元格标量值（支持大写列字母或列标题名） |
| **本表列名 + 上行偏移** | `B$1`、`余额$1`、`[期末余额]$2` | **相对坐标（向上偏移）**：`列名$N`（`N > 0`）调用当前数据行**往上第 `N` 行**（`$1` 即上一行）的该列值；超出首条数据行时返回 `null`（不跨入标题行） |
| **本表列名 + 下行偏移** | `B$-1`、`收入$-1`、`[计划值]$-2` | **相对坐标（向下偏移）**：`列名$-N`（`N > 0`）调用当前数据行**往下第 `N` 行**（`$-1` 即下一行）的该列值；超出末条数据行时返回 `null`（不跨入表尾行） |
| **矩形区域（绝对范围）** | `A2:C10`、`销售表::B2:B20`、`明细页::销售表::B2:B20` | **绝对坐标区域**：始终返回该固定矩形区域的 `RangeView` 对象 |
| **整列引用（区域）** | `B:B`、`B:D`、`金额:金额`、`销售表::B:B`、`销售表::[金额]` | 返回整列数据行的 `RangeView` 对象（默认自动排除标题行与表尾行；如需包含全部行使用 `ALL(B:B)`） |

> **偏移方向与越界规则说明**：
> - `列名$0` 等价于 `列名`（当前行）；正整数 `$k` 表示回溯上第 `k` 个数据行（`rowIdx - k`），负整数 `$-k` 表示前瞻下第 `k` 个数据行（`rowIdx + k`）。
> - 行偏移严格按表格正文数据行的视觉顺序（`order_key`）定位，**自动跳过标题行与表尾行**，且不受临时筛选隐藏（`filtered_out`）破坏。
> - 当 `rowIdx - k < 0` 或 `rowIdx - k >= dataRowCount`（越出数据行边界）时，返回 `null`（不报错 `#REF!`），便于用 `余额$1 ?? 0` 优雅处理首行/末行边界。

### 2.3 JS 混合公式示例（列级公式）

```javascript
// 1. 同行相对列计算（列标题名或大写列字母）
= 数量 * 单价 * (1 - 折扣)
= A + B * 0.13

// 2. 相对列 + 绝对单元格参数（单元格名始终为绝对坐标，每行共享同一基准值）
= 税前金额 * (1 + 税率表::B2)
= 金额 / B1

// 3. 上一行累计计算（自列 lag 递归：首行 余额$1 为 null，经 ?? 0 取初值）
= (余额$1 ?? 0) + 收入 - 支出
= (D$1 ?? 0) + B - C

// 4. 环比变化 / 下一行前瞻对比（正偏移 $1 取上一行，负偏移 $-1 取下一行）
= 收入$1 ? (收入 - 收入$1) / 收入$1 : null
= 计划$-1 != null ? 计划$-1 - 计划 : 0

// 5. 占比计算与现代 JS 链式数组操作 + RangeView 语法糖
= 金额 / SUM(金额:金额)
= 销售明细::C:C.filter(v => typeof v === "number" && v > 1000).avg()
= B2:B100.filter(v => v > 阈值表::A1).sum()

// 6. 字符串正则、JSON 解析、日期与三元运算
= 订单文本?.match(/ORD-(\d+)/)?.[1] ?? "无订单号"
= JSON.parse(载荷).items.length
= IF(得分 >= 60, "及格", "不及格")

// 7. 多语句复杂业务逻辑（代码块模式）
= {
  const prev = 余额$1 ?? 期初配置::B2;
  const delta = 收入 - 支出;
  const fee = delta > 0 ? delta * 0.01 : 0;
  return Math.round((prev + delta - fee) * 100) / 100;
}
```

### 2.4 引用与 JS 标识符消歧规则（关键设计）

为避免转译器误伤合法 JavaScript 代码，同时清晰区分绝对单元格、相对列名与行偏移语法，词法与作用域分析遵循以下严格规则：

1. **永不转译的上下文**：
   - 字符串字面量（`'A1'`、`"单价"`、`"B$1"`）；
   - 模板字符串静态文本段（但会递归转译 `${ ... }` 插值表达式内部，如 ``=`本期: ${金额}元` ``）；
   - 单行/多行注释（`// A1`、`/* 余额$1 */`）；
   - 正则表达式字面量（`/[A-Z]\d+/g`）；
   - 属性访问点号右侧（`obj.A`、`data.B2`、`item.单价`）；
   - 对象字面量键名（`{ A: 100, 单价: 50 }`，注意与整列/区域 `A:B`、`A1:B2` 区分：仅当不在对象字面量键位置且冒号两侧均为合法单元格或列引用时识别为区域）；
   - 已被局部声明遮蔽的标识符（`const A = 10`、`let B1 = 2`、箭头函数参数 `(x) => x * 2`）。
2. **`列名$偏移` 词法优先规则**：
   - 标准 JS 会把 `B$-1` 拆分为标识符 `B$`、减号 `-` 和数字 `1`。因此 `ousia_formula` 的 JS 感知词法分析器在识别合法列名（大写列字母、本表列标题名或 `[列名]`）后，若**紧邻（无空白）**出现 `$` 加可选负号 `-` 及非负整数（匹配正则 `\$[-]?\d+`），将整体合并为一个**列行偏移引用 Token**（如 `B$1`、`B$-1`、`余额$1`、`余额$-1`、`[期末余额]$-1`）。
   - 若要对列值做减法，使用常规减号即可（`余额 - 1`、`B - 1`）；不再支持传统 `$A$1` / `A$1` 锁定符，彻底消除 `A$1` 与“A 列上一行”的语法歧义。
3. **列字母、列标题名与绝对单元格区分**：
   - **绝对单元格名**：匹配 `[A-Z]+\d+`（大写列字母 + 行号，如 `B1`、`AA10`、`B0`），天然与列名区分。行号就是行的位置：标题行是 `0`，数据行从 `1` 开始。
   - **裸列字母**：严格要求**大写**且落在本表列范围内（如 `A`、`B`、`AA`）；小写变量（如 `x => x > 100`、`a + b`）绝不误识别为列字母。
   - **列标题名**：匹配本表标题行（第 0 行）的列标题文本（如 `单价`、`余额`）；若标题含空格、运算符、数字开头，或与 JS 关键字/内置全局名（如 `Date`、`Math`）重名，必须使用方括号显式引用（如 `[2026 单价]`、`[Date]`、`[Date]$1`）。
4. **作用域解析优先级**：
   - `JS 局部声明（const/let/var/参数）` > `显式跨表或方括号引用（Table::B2 / [列名] / [列名]$k）` > `本表绝对单元格名（B2）` > `本表列引用（列名$k / 列标题名 / 大写列字母）` > `全局内置函数与 JS 全局对象`。
   - 浮动列公式编辑器中，所有成功识别的引用都会实时渲染为**彩色胶囊**（区分绝对单元格、相对列、上下行偏移），所见即所得，无隐式黑盒。

---

## 3. 编译与转译管线（Lexer → Column IR → QuickJS Bytecode）

由于公式属于列而非单格，**每个公式列只需编译一次**（生成 1 份结构化 IR 与 1 个缓存的 QuickJS 字节码函数），对该列 10,000 个数据行求值时复用同一份编译产物，仅切换当前行上下文，内存占用与编译耗时较单格公式降低 2–3 个数量级。

```mermaid
flowchart LR
    Src["列级公式源码<br/>= (余额$1 ?? 期初::B2) + 收入 - 支出"] --> Lex["JS 感知词法分析器<br/>(识别字符串/注释/作用域/单元格/列名/偏移 $k)"]
    Lex --> Resolve["引用解析器<br/>(列名/单元格 -> 稳定 table_id/col_id/row_id + row_delta)"]
    Resolve --> IR["列级结构化公式 IR<br/>(table_cols.formula_ir_json)"]
    Resolve --> Emit["JS 代码生成（每列仅编译 1 份）<br/>return ((__C(0) ?? __C(1)) + __C(2) - __C(3));"]
    Emit --> Compile["QuickJS 字节码编译<br/>(列级缓存 JSValue 函数体，逐行绑定行上下文求值)"]
    IR --> DAG["展开/维护行实例级 DAG 依赖边"]
    IR --> Render["重建人类可读源码与彩色胶囊"]
```

### 3.1 转译输出示例
假设用户在“收支明细”（`table_id = 10`）的 `D` 列（标题为 `余额`，`col_id = 204`）设置列公式：
```javascript
= (余额$1 ?? 参数表::B2) + 收入 - 支出
```

1. **提取出的结构化引用槽位（存入 `table_cols.formula_ir_json`）**：
   ```json
   {
     "version": 2,
     "mode": "expr",
     "template": "(__C(0) ?? __C(1)) + __C(2) - __C(3)",
     "refs": [
       {
         "slot": 0,
         "kind": "col_rel",
         "table_id": 10,
         "col_id": 204,
         "row_delta": -1,
         "use_header_name": true
       },
       {
         "slot": 1,
         "kind": "cell_abs",
         "table_id": 12,
         "explicit_table": true,
         "row_id": 302,
         "col_id": 402
       },
       {
         "slot": 2,
         "kind": "col_rel",
         "table_id": 10,
         "col_id": 202,
         "row_delta": 0,
         "use_header_name": true
       },
       {
         "slot": 3,
         "kind": "col_rel",
         "table_id": 10,
         "col_id": 203,
         "row_delta": 0,
         "use_header_name": true
       }
     ]
   }
   ```
   > **槽位 `kind` 完整枚举**：
   > - `col_rel`：本表列相对引用（`col_id` + `row_delta`：`0` 表示当前行，`-N` 对应 `$N` 上 N 行，`+N` 对应 `$-N` 下 N 行）；
   > - `cell_abs`：绝对单元格引用（稳定 `table_id` + `row_id` + `col_id`）；
   > - `range_abs`：绝对矩形区域引用（稳定 `table_id` + 起止 `row_id`/`col_id`）；
   > - `col_range`：整列区域引用（稳定 `table_id` + 起止 `col_id`，返回 `RangeView`）。

2. **最终交给 QuickJS 编译的列级包裹函数**：
   ```javascript
   (function(__C, __R) {
     "use strict";
     return ((__C(0) ?? __C(1)) + __C(2) - __C(3));
   })
   ```
   - 当源码为代码块模式（如 `= { const prev = 余额$1 ?? 0; return prev + 收入; }`）或包含顶层 `const`/`let`/`return` 语句时，直接生成 `(function(__C, __R) { "use strict"; <statements> })`。

### 3.2 结构变更时的自动引用维护（零重解析！）
得益于 `table_cols.formula_ir_json` 中全部保存的是稳定 ID（`table_id`, `row_id`, `col_id`）：
- **新增 / 删除 / 拖拽重排数据行**：
  - 所有公式列自动对新行求值，无需复制公式或重算偏移；
  - 绝对单元格引用（`cell_abs`）与绝对区域（`range_abs`）锚定原 `row_id`，仅在 UI 渲染源码时将显示坐标自动更新（如 `B2` -> `B3`）；
  - 含非零行偏移（`row_delta != 0`，如 `余额$1`、`收入$-1`）的公式列自动刷新受影响行的相邻依赖边并增量重算。
- **重命名列标题、表格或工作表**：
  - `col_id` 与 `table_id` 保持不变：若列标题由 `单价` 改为 `含税单价`，引用该列的公式显示文本自动更新为 `含税单价`（或 `含税单价$1`），无需全文正则替换。
- **拖拽重排列顺序**：`col_id` 不变，使用列字母引用的显示文本自动同步为新列字母（如 `B` -> `C`），语义完全准确。
- **标题行固定在第 0 行**：在表格顶部插入的行排在标题行下面，所以指向标题行的坐标（`B0`）不随插入变化；按坐标引用标题单元格的公式列订阅这个单元格，标题一改就重算，显示文本仍是 `B0`。
- **在绝对区域中间插入新行**：因 `start_row_id` 与 `end_row_id` 锚定区域两端，中间插入的新行天然落入 `[start_pos, end_pos]` 区间，区域自动扩张。
- **删除被引用的行/列/表**：对应引用槽位标记为 `dangling: true`，执行时 `__C(slot)` / `__R(slot)` 立即抛出 `#REF!` 错误，编辑器中该胶囊变红显示 `#REF!`。

---

## 4. 运行时宿主对象与值语义（`__C` / `__R` / `RangeView`）

### 4.1 单元格值解析与 JS 值映射规则（`__C(slot)`）

列公式对某条数据行 `currentDataRowIdx` 求值时，`__C(slot)` 按槽位类型解析目标值：
- **`cell_abs`（绝对单元格）**：直接读取固定坐标 `(table_id, row_id, col_id)` 的单元格值；若目标行/列/表已删除则抛出 `#REF!`。指向标题行（第 0 行）的引用读到的是那一列的标题单元格。
- **`col_rel`（相对列 / 行偏移）**：计算目标数据行下标 `targetIdx = currentDataRowIdx + row_delta`（`列名` 为 `0`，`列名$1` 为 `-1`，`列名$-1` 为 `+1`）；
  - 若 `targetIdx < 0` 或 `targetIdx >= dataRowCount`（越出正文数据行范围，不会误读标题行或表尾行），直接返回 **`null`**；
  - 否则读取 `(table_id, dataRows[targetIdx], col_id)` 的单元格值。

读取到的单元格值按以下规则映射为 JS 值：

| OusiaSheets 单元格类型 | JS 运行时值 | 说明 |
| --- | --- | --- |
| `Empty`（空单元格或行偏移越界） | `null` | JS 中 `null + 5 === 5`、`!null === true`、`null ?? 0 === 0`，兼顾算术与空值判断 |
| `Number` | `number`（IEEE-754 double） | 原生数值运算 |
| `String` | `string` | 原生 UTF-16 字符串 |
| `Boolean` | `boolean` | 复选框单元格直接返回 `true` / `false` |
| `DateTime` | `Date` 对象 | 可直接调用 `.getFullYear()`、相减得毫秒差 |
| `Duration` | `number`（毫秒）或 `Duration` 包装对象（`valueOf()` 返回毫秒） | 兼顾算术运算与 `.hours` / `.days` 属性读取 |
| `JsonObject/Array` | 原生 JS Object / Array | 支持公式直接返回数组或对象供下游公式继续消费 |
| `Error`（上游单元格报错） | 立即抛出 `FormulaError`（错误传播） | 除非被 `IFERROR(...)` 或 JS `try { ... } catch` 捕获 |

> **求值结果回写规则**：
> - 返回 `NaN` 或 `Infinity`（如除零 `1/0`）-> 映射为 `#DIV/0!` 或 `#VALUE!`（可通过函数语义区分）；
> - 返回 `undefined` 或 `null` -> 该行缓存结果为空值；
> - 返回 `Date` -> 缓存为 `DateTime`；
> - 返回普通对象/数组 -> 缓存为 `JsonObject/Array`（单元格默认显示紧凑 JSON 预览，下游公式可直接按对象/数组访问）。

### 4.2 `RangeView` 区域代理对象 API
`__R(slot)` 返回一个轻量 C++ 宿主类绑定的 `RangeView` 实例（惰性求值，不提前复制无关元数据）：

- **迭代与展平**：实现 `[Symbol.iterator]`（按行优先顺序遍历单元格值）；支持 `[...A2:B5]` 展开语法。
- **二维结构属性**：
  - `.rows` -> `Array<Array<Value>>`（二维行数组）
  - `.cols` -> `Array<Array<Value>>`（二维列数组）
  - `.rowCount` / `.colCount` / `.length`
  - `.cell(r, c)`（0-based 相对坐标取值）
- **高频数组高阶方法（与 JS `Array` 一致）**：
  - `.map(fn)`、`.filter(fn)`、`.reduce(fn, init)`、`.flat()`、`.find(fn)`、`.some(fn)`、`.every(fn)`、`.forEach(fn)`、`.at(idx)`、`.slice(start, end)`
- **电子表格聚合快捷方法**：
  - `.nums()`：过滤出全部有效数值（跳过空值与文本），返回 `number[]`
  - `.sum()` / `.avg()` / `.min()` / `.max()` / `.median()` / `.count()` / `.countNums()` / `.unique()`
  - `.compact()`：剔除 `null` / `""` 空单元格
- **整列引用智能范围（Apple Numbers 行为）**：
  - 当使用整列引用 `B:B` 或 `金额:金额` 时，默认自动排除该表的**标题行**与**表尾行**；如需包含全部行，可使用 `ALL(B:B)`。

---

## 5. 依赖图（DAG）与增量重算引擎

### 5.1 两层依赖模型：列级订阅 + 行实例级求值图

公式定义与编译产物在**列级**共享，而求值与循环检测在**数据行实例级**精确运行，兼顾极低内存占用与精细增量重算：

```cpp
struct ColumnKey {
    EntityId tableId;
    EntityId colId;
};

struct CellKey {
    EntityId tableId;
    EntityId rowId;
    EntityId colId;
};

struct ColRelativeSub {
    ColumnKey consumerCol;      // 下游公式列
    int32_t rowDelta;           // 0 = 当前行, -N = 上 N 行 ($N), +N = 下 N 行 ($-N)
};

struct RangeSubscription {
    ColumnKey consumerCol;      // 依赖此区域的整个公式列（整列仅需 1 条订阅！）
    EntityId targetTableId;
    bool isWholeCol = false;
    EntityId startRowId, endRowId;
    EntityId startColId, endColId;
};
```

- **同表列相对订阅**：`unordered_map<ColumnKey, SmallVector<ColRelativeSub>> colRelDependents`。当数据列 `(table, col)` 的第 `i` 行发生变更时，对于订阅它的下游公式列（偏移 `rowDelta`），精准定位受影响的行 `i - rowDelta`（例如 `B$1` 中 `rowDelta = -1`，则 `B` 的第 `i` 行变更精准触发目标列第 `i + 1` 行标脏！）。
- **绝对单元格订阅**：`unordered_map<CellKey, SmallVector<ColumnKey>> absCellDependents`。当被绝对引用的参数单元格（如 `税率表::B2`）变更时，标脏依赖它的公式列的全部数据行。
- **区域 / 整列订阅**：按 `targetTableId` 分桶的 `std::vector<RangeSubscription>`。因订阅粒度为公式列（`ColumnKey`）而非逐行单元格，50,000 行大表中引用整列 `B:B` 仅产生 **1 条**订阅记录而非 50,000 条！
- **自定义函数依赖**：`unordered_map<std::string, SmallVector<ColumnKey>> customFnDependents`，当用户修改自定义函数 `calcTax()` 后，精准标脏全部调用 `calcTax` 的公式列。

### 5.2 增量拓扑重算与自列递归 / 循环引用检测

1. **行实例级标脏传播（Dirty Propagation）**：
   - 从变更源出发，按上述索引展开得到所有受影响的公式列数据行实例 `CellKey(tableId, rowId, colId)`，构成**脏子图（Dirty Subgraph）**。
   - **支持合法的自列行偏移递归**：例如公式列 `余额` 定义为 `= (余额$1 ?? 0) + 收入 - 支出`，在行实例级展开为有向无环链 `(row[0], 余额) -> (row[1], 余额) -> (row[2], 余额) -> ...`（其中 `row[0]` 越界读 `null`），属于合法 DAG，而非循环引用！修改第 50 行 `收入` 时，仅从第 50 行向后传播重算，前 49 行完全跳过。
2. **局部拓扑排序（Kahn's Algorithm）**：仅在脏子图内计算入度并排序：
   - 正常有向无环节点按拓扑序依次求值（上游先算、下游后算，每个脏行实例**恰好只算一次**）；
   - 若排序结束后仍有未出队节点，说明存在真正的**循环引用**（例如同列自引用 `= A`、双列互引用 `A = B` 与 `B = A`，或跨行闭环 `A = B$1` 与 `B = A$-1`），将这些环上节点及其下游统一标记为 `#CYCLE!` 错误，且不进入 JS 执行。
3. **短路剪枝（Value-Equality Cutoff）**：若某中间公式行重算后的结果与旧缓存值严格相等（例如 `IF(金额 > 100, "高", "低")` 中 `金额` 从 `120` 变为 `150`，结果仍为 `"高"`），且下游没有易变函数，则停止继续向其下游传播，大幅减少无效重算。

---

## 6. QuickJS-ng 安全沙箱与错误模型

### 6.1 沙箱隔离与资源配额
每个公式求值 Worker 拥有完全隔离的 `JSRuntime` 与 `JSContext`：
- **禁止外部副作用**：不注入任何文件系统、网络、子进程、环境变量或原生系统接口；公式求值原则上是**纯函数（Pure Evaluation）**。
- **硬性资源保护**：
  - 单次行求值超时：`js_timeout_ms`（默认 `2000ms`，可在文稿检查器调整），通过 `JS_SetInterruptHandler` 每约 10,000 条字节码指令检查一次时间与 `calcEpoch` 取消标记。
  - 内存上限：单 `JSRuntime` 上限 `32 MB`（`JS_SetMemoryLimit`），防止 `new Array(1e9)` 导致 OOM。
  - 调用栈上限：`512 KB`（`JS_SetMaxStackSize`），防止无限递归崩栈。
- **异常隔离**：
  - **编译期错误**（如 `#SYNTAX!`）：列公式无法通过语法校验时，该公式列所有数据行均显示对应错误（并在列头 `fx` 显示红点告警）。
  - **运行期单行异常**（如某行除零 `#DIV/0!`、超时 `#TIMEOUT!` 或 `#OOM!`）：隔离在当前行结果，不影响同一公式列其他正常数据行的求值，随后重建或 GC 清理上下文，绝不影响主应用稳定性。

### 6.2 统一错误码规范

| 错误显示 | 内部枚举 | 典型触发原因 |
| --- | --- | --- |
| `#SYNTAX!` | `SyntaxError` | JS 语法错误或无效的列名/单元格/区域引用写法 |
| `#REF!` | `RefError` | 引用的表、列或绝对单元格已被删除，或列名不存在 |
| `#CYCLE!` | `CycleError` | 同行自引用、列间互引用或行偏移形成闭环（如 `A = B$1` 且 `B = A$-1`） |
| `#DIV/0!` | `DivByZero` | 除以 0 或 `AVG` 空集且未处理 |
| `#TYPE!` | `TypeError` | JS 运行时 `TypeError`（如对 `null` 调方法） |
| `#VALUE!` | `ValueError` | 参数类型不合法、返回 `NaN` 等 |
| `#NAME!` | `NameError` | 调用了未定义的变量、列名或函数名（`ReferenceError`） |
| `#TIMEOUT!` | `Timeout` | 死循环或计算耗时超过阈值被中断 |
| `#OOM!` | `OutOfMemory` | 超出沙箱内存上限 |
| `#JS_ERR!` | `RuntimeError` | 用户主动 `throw new Error("...")` 或其他 JS 异常 |

悬停在带有错误红三角的单元格上，将显示结构化 Tooltip（包含错误码、具体异常信息与出错位置）。

---

## 7. 内置函数库与自定义 JS 函数

### 7.1 内置电子表格函数（首期核心集合）
所有内置函数同时支持传入普通参数、JS 数组以及 `RangeView`（自动展平）：
- **数学与统计**：`SUM`, `AVG` / `AVERAGE`, `MIN`, `MAX`, `MEDIAN`, `STDEV`, `COUNT`, `COUNTA`, `COUNTIF`, `SUMIF`, `SUMIFS`, `ROUND`, `FLOOR`, `CEIL`, `ABS`, `POW`, `SQRT`, `MOD`, `RAND`, `RANDBETWEEN`
- **逻辑与容错**：`IF`, `IFS`, `SWITCH`, `AND`, `OR`, `NOT`, `IFERROR`, `ISBLANK`, `ISNUMBER`, `ISTEXT`, `ISERROR`, `COALESCE`
- **查找与引用**：`VLOOKUP`, `HLOOKUP`, `XLOOKUP`, `INDEX`, `MATCH`, `ROW`, `COL`, `ROWS`, `COLS`, `ALL`
- **文本处理**：`CONCAT`, `TEXTJOIN`, `LEFT`, `RIGHT`, `MID`, `LEN`, `TRIM`, `UPPER`, `LOWER`, `REPLACE`, `SPLIT`, `REGEXMATCH`, `REGEXEXTRACT`, `TEXT`
- **日期与时间**：`NOW`, `TODAY`, `DATE`, `YEAR`, `MONTH`, `DAY`, `WEEKDAY`, `DATEDIF`, `DATEADD`
- **财务（按需扩展）**：`PMT`, `FV`, `PV`, `NPV`, `IRR`

### 7.2 用户自定义 JS 函数（Custom Script Library）
用户可在文档内编写 ES Module 风格的自定义函数，存入 SQLite `custom_functions` 表，并在任意表格的列公式中直接调用：

```javascript
// custom_functions.name = "finance_utils"
/**
 * 计算个人所得税（示例）
 * @param {number} taxable 应纳税所得额
 */
export function calcTax(taxable) {
  if (taxable <= 0) return 0;
  if (taxable <= 36000) return taxable * 0.03;
  if (taxable <= 144000) return taxable * 0.10 - 2520;
  return taxable * 0.20 - 16920;
}
```

- 保存模块时，引擎先在独立测试上下文中校验语法并导出所有 `export function` 符号，挂载到公式沙箱的全局命名空间（支持直接调用 `= calcTax(应纳税所得额)`、`= calcTax(B)` 或带模块前缀 `= finance_utils.calcTax(应纳税所得额)`）。
- 自动检测模块名与内置函数冲突并给出明确提示。
