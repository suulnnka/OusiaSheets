# 04. JS 公式引擎设计（JS Formula Engine）

> **OusiaSheets** 的核心技术特色在于将 **Apple Numbers 的直觉化单元格引用体验** 与 **现代 JavaScript（ES2023+）的全部表达能力** 深度融合。本文档详细定义语法规范、词法/转译管线、运行时对象模型、DAG 依赖图、结构变更引用重写以及 QuickJS-ng 安全沙箱。
>
> **与 SQL 查询的职责边界**：单元格公式仅支持 JS 混合公式，**不支持在单元格内编写 SQL**；跨表 `JOIN` / `GROUP BY` / 窗口函数等集合查询请使用独立的只读 SQL 查询引擎（见 [06. SQL 查询引擎设计](06-sql-query-engine.md)）。同时，普通表的 JS 公式可以像引用普通表一样直接引用画布上的**只读 SQL 查询结果表**（例如 `= 部门汇总SQL::B2:B10.sum()`）。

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

## 2. 混合公式语法规范

所有公式以 `=` 开头。支持**单表达式模式**与**多语句代码块模式**。

### 2.1 单元格与区域引用语法糖

| 引用类型 | 语法示例 | 含义说明 |
| --- | --- | --- |
| 本表相对/绝对单元格 | `A1`、`$A1`、`A$1`、`$A$1` | `$` 锁定列或行（用于自动填充偏移） |
| 本表矩形区域 | `A1:C10`、`$B$2:B20` | 返回 `RangeView` 对象 |
| 整列 / 整行引用 | `B:B`、`2:2`、`B:D` | 引用整列或整行（自动跳过标题行/表尾行可通过 `DATA(B:B)` 或默认策略控制，见 4.2 节） |
| 同工作表跨表引用 | `收入表::B2`、`'2026 收入'::B2:B20` | 含空格或特殊字符的表名使用单引号包裹 |
| 跨工作表跨表引用 | `明细页::收入表::B2:B20` | 完整三维寻址 `Sheet::Table::Ref` |
| Numbers 语义标题引用 | `收入表::[一月]`、`@[单价]` | `@[列名]` 引用当前行与该标题列交叉的单元格（结构化行内计算极其直观！） |

### 2.2 JS 混合公式示例

```javascript
// 1. 经典表格直觉写法（完全自然）
= A1 + B1 * 0.13
= SUM(B2:B20)
= IF(C2 >= 60, "及格", "不及格")

// 2. 现代 JS 链式数组操作 + RangeView 语法糖
= B2:B100.filter(v => v > 1000).avg()
= 销售明细::C2:C500.filter(x => typeof x === "number").reduce((acc, v) => acc + v, 0)

// 3. 字符串正则、JSON 解析、日期与三元运算
= A2?.match(/ORD-(\d+)/)?.[1] ?? "无订单号"
= JSON.parse(D2).items.length

// 4. 同行语义引用（类 Numbers 标题名引用）
= @[数量] * @[单价] * (1 - @[折扣])

// 5. 多语句复杂业务逻辑（代码块模式）
= {
  const rows = A2:C50.rows;
  const total = rows
    .filter(([cat, qty, price]) => cat === "研发" && qty > 0)
    .reduce((sum, [, qty, price]) => sum + qty * price, 0);
  return Math.round(total * 100) / 100;
}
```

### 2.3 单元格引用与 JS 标识符消歧规则（关键设计）

为避免转译器误伤合法 JavaScript 代码，词法与作用域分析遵循以下严格规则：

1. **永不转译的上下文**：
   - 字符串字面量（`'A1'`、`"B2:B5"`）；
   - 模板字符串静态文本段（但会递归转译 `${ ... }` 插值表达式内部，如 ``=`总计: ${SUM(A1:A5)}元` ``）；
   - 单行/多行注释（`// A1`、`/* B2 */`）；
   - 正则表达式字面量（`/[A-Z]\d+/g`）；
   - 属性访问点号右侧（`obj.A1`、`data.B2`）；
   - 对象字面量键名（`{ A1: 100 }`，注意与区域 `A1:B2` 区分：仅当冒号右侧紧跟合法单元格坐标且不在对象字面量键位置时识别为区域）；
   - 已被局部声明遮蔽的标识符（`const A1 = 10`、箭头函数参数 `(a1) => a1 * 2`）。
2. **大小写规范与作用域优先级**：
   - 推荐并规范化使用**大写列字母**（`A1`、`AA10`、`A1:C5`）；点击画布或补全插入的引用一律生成大写。
   - 若用户手敲小写裸坐标（如 `= a1 + b1`），且 `a1`/`b1` 未在当前 JS 作用域声明、也不是全局 JS 内置名，则尝试按单元格坐标解析并在浮动编辑器中立即渲染为彩色胶囊；用户一旦看到胶囊即明确系统已将其识别为单元格引用。
   - 当存在命名冲突时，JS 局部声明 > 跨表/语义显式引用（`Table::A1` / `@[列]`） > 本表单元格坐标 > 全局函数。

---

## 3. 编译与转译管线（Lexer → IR → QuickJS Bytecode）

```mermaid
flowchart LR
    Src["用户输入源码<br/>= B2:B10.filter(x => x > C1).sum()"] --> Lex["JS 感知词法分析器<br/>(区分字符串/注释/正则/作用域/引用)"]
    Lex --> Resolve["引用解析器<br/>(坐标/标题名 -> 稳定 table_id/row_id/col_id)"]
    Resolve --> IR["结构化公式 IR<br/>(formula_ir_json 存入 SQLite)"]
    Resolve --> Emit["JS 代码生成<br/>return (__R(0).filter(x => x > __C(1)).sum());"]
    Emit --> Compile["QuickJS 字节码编译<br/>(JS_Eval / 缓存 JSValue 函数体)"]
    IR --> DAG["注册/更新 DAG 依赖边"]
    IR --> Render["重建人类可读源码与彩色胶囊"]
```

### 3.1 转译输出示例
假设用户在“预算表”（`table_id = 10`）的 `D2` 单元格输入：
```javascript
= B2:B10.filter(x => x > 预算表::$C$1).sum() * 1.05
```

1. **提取出的结构化引用槽位（存入 `cells.formula_ir_json`）**：
   ```json
   {
     "version": 1,
     "mode": "expr",
     "template": "__R(0).filter(x => x > __C(1)).sum() * 1.05",
     "refs": [
       {
         "slot": 0,
         "kind": "range",
         "table_id": 10,
         "explicit_table": false,
         "start_row_id": 102, "start_col_id": 202, "lock_start_row": false, "lock_start_col": false,
         "end_row_id": 110,   "end_col_id": 202,   "lock_end_row": false,   "lock_end_col": false
       },
       {
         "slot": 1,
         "kind": "cell",
         "table_id": 10,
         "explicit_table": true,
         "row_id": 101, "col_id": 203, "lock_row": true, "lock_col": true
       }
     ]
   }
   ```
2. **最终交给 QuickJS 编译的包裹函数**：
   ```javascript
   (function(__C, __R) {
     "use strict";
     return (__R(0).filter(x => x > __C(1)).sum() * 1.05);
   })
   ```
   - 当源码为代码块模式（如 `= { const a = A1; return a * 2; }`）或包含顶层 `const`/`let`/`return` 语句时，直接生成 `(function(__C, __R) { "use strict"; <statements> })`。

### 3.2 结构变更时的自动引用维护（零重解析！）
得益于 `formula_ir_json` 中全部保存的是稳定 ID（`table_id`, `row_id`, `col_id`）：
- **插入/删除无关行或列**：所有引用槽位指向的 `row_id` / `col_id` 纹丝不动；仅在 UI 显示公式源码或保存时，根据当前 `order_key` 映射把 `row_id=102` 渲染成新的行号（例如从 `B2:B10` 自动变成 `B3:B11`）。
- **重命名表格或工作表**：`table_id` 不变，公式立即自动显示新表名（`预算表::$C$1` -> `2026预算::$C$1`），无需全文正则替换。
- **拖拽重排行/列顺序**：单元格引用自动跟随被移动的行/列，结果保持准确。
- **在区域中间插入新行**：因 `start_row_id` 与 `end_row_id` 锚定区域两端，中间插入的新行天然落入 `[start_pos, end_pos]` 区间，区域自动扩张！
- **删除被引用的行/列/表**：对应引用槽位标记为 `dangling: true`，执行时 `__C(slot)` 立即抛出 `#REF!` 错误，编辑器中该胶囊变红显示 `#REF!`。
- **自动填充拖拽公式**：复制 `formula_ir_json` 时，对未设置 `lock_row` / `lock_col` 的槽位，按偏移量 `(+dRow, +dCol)` 查找目标位置对应的 `row_id` / `col_id` 并生成新槽位。

---

## 4. 运行时宿主对象与值语义（`__C` / `__R` / `RangeView`）

### 4.1 单元格值到 JS 值的映射规则（`__C(slot)`）

| OusiaSheets 单元格类型 | JS 运行时值 | 说明 |
| --- | --- | --- |
| `Empty`（空单元格） | `null` | JS 中 `null + 5 === 5`、`!null === true`、`null ?? 0 === 0`，兼顾算术与空值判断 |
| `Number` | `number`（IEEE-754 double） | 原生数值运算 |
| `String` | `string` | 原生 UTF-16 字符串 |
| `Boolean` | `boolean` | 复选框单元格直接返回 `true` / `false` |
| `DateTime` | `Date` 对象 | 可直接调用 `.getFullYear()`、相减得毫秒差 |
| `Duration` | `number`（毫秒）或 `Duration` 包装对象（`valueOf()` 返回毫秒） | 兼顾算术运算与 `.hours` / `.days` 属性读取 |
| `JsonObject/Array` | 原生 JS Object / Array | 支持公式直接返回数组或对象供下游公式继续消费 |
| `Error`（上游单元格报错） | 立即抛出 `FormulaError`（错误传播） | 除非被 `IFERROR(...)` 或 JS `try { ... } catch` 捕获 |

> **求值结果回写规则**：
> - 返回 `NaN` 或 `Infinity`（如除零 `1/0`）-> 映射为 `#DIV/0!` 或 `#VALUE!`（可通过单元格/函数区分）；
> - 返回 `undefined` 或 `null` -> 显示为空值；
> - 返回 `Date` -> 存储为 `DateTime`；
> - 返回普通对象/数组 -> 存储为 `JsonObject/Array`（单元格默认显示紧凑 JSON 预览，下游公式可直接按对象/数组访问）。

### 4.2 `RangeView` 区域代理对象 API
`__R(slot)` 返回一个轻量 C++ 宿主类绑定的 `RangeView` 实例（惰性求值，不提前复制无关元数据）：

- **迭代与展平**：实现 `[Symbol.iterator]`（按行优先顺序遍历单元格值）；支持 `[...A1:B5]` 展开语法。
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
  - 当使用整列引用 `B:B` 时，默认自动排除该表的**标题行**与**表尾行**（防止在表尾行写 `= SUM(B:B)` 导致自身循环引用！）；如需包含全部行，可使用 `ALL(B:B)`。

---

## 5. 依赖图（DAG）与增量重算引擎

### 5.1 混合依赖索引结构
如果一张表有 50 个公式都引用了整列 `B:B`（50,000 行），把每个单元格都展开成点对点边会导致 $2.5 \times 10^6$ 条边，内存与更新成本极高。因此 `DependencyGraph` 采用**点订阅 + 区域订阅混合索引**：

```cpp
struct CellKey {
    EntityId tableId;
    EntityId rowId;
    EntityId colId;
};

struct RangeSubscription {
    CellKey consumer;           // 依赖此区域的公式单元格
    EntityId targetTableId;
    // 动态解析出的视觉区间 [rMin, rMax] x [cMin, cMax]（或整列/整行标记）
    bool isWholeCol = false;
    bool isWholeRow = false;
    EntityId startRowId, endRowId;
    EntityId startColId, endColId;
};
```

- **精确单格依赖**：`unordered_map<CellKey, SmallVector<CellKey>> pointDependents`（$O(1)$ 查找）。
- **区域依赖**：按 `targetTableId` 分桶的 `std::vector<RangeSubscription>`（表级索引，每次变更定位脏单元格在当前表的 `(rowPos, colPos)` 后快速匹配命中区域）。
- **自定义函数依赖**：`unordered_map<std::string, SmallVector<CellKey>> customFnDependents`，当用户修改自定义函数 `tax()` 后，精准标脏全部调用 `tax` 的单元格。

### 5.2 增量拓扑重算与循环引用检测
1. **标脏传播（Dirty Propagation）**：从发生变更的源单元格集合出发，通过 BFS/DFS 找到所有直接和间接下游依赖节点，构成**脏子图（Dirty Subgraph）**。
2. **局部拓扑排序（Kahn's Algorithm）**：仅在脏子图内计算入度并排序：
   - 正常有向无环节点按拓扑序依次求值（上游先算、下游后算，每个脏单元格**恰好只算一次**）；
   - 若排序结束后仍有未出队节点，说明存在**循环引用**，将这些环上节点及其下游统一标记为 `#CYCLE!` 错误，且不进入 JS 执行。
3. **短路剪枝（Value-Equality Cutoff）**：若某中间公式重算后的结果与旧缓存值严格相等（例如 `IF(A1 > 10, "高", "低")` 中 `A1` 从 `12` 变为 `15`，结果仍为 `"高"`），且下游没有易变函数，则可停止继续向其下游传播，大幅减少无效重算。

---

## 6. QuickJS-ng 安全沙箱与错误模型

### 6.1 沙箱隔离与资源配额
每个公式求值 Worker 拥有完全隔离的 `JSRuntime` 与 `JSContext`：
- **禁止外部副作用**：不注入任何文件系统、网络、子进程、环境变量或原生系统接口；公式求值原则上是**纯函数（Pure Evaluation）**。
- **硬性资源保护**：
  - 单次求值超时：`js_timeout_ms`（默认 `2000ms`，可在文稿检查器调整），通过 `JS_SetInterruptHandler` 每约 10,000 条字节码指令检查一次时间与 `calcEpoch` 取消标记。
  - 内存上限：单 `JSRuntime` 上限 `32 MB`（`JS_SetMemoryLimit`），防止 `new Array(1e9)` 导致 OOM。
  - 调用栈上限：`512 KB`（`JS_SetMaxStackSize`），防止无限递归崩栈。
- **异常隔离**：单格 OOM 或超时仅导致该单元格置为 `#OOM!` / `#TIMEOUT!`，随后重建或 GC 清理上下文，绝不影响主应用稳定性。

### 6.2 统一错误码规范

| 错误显示 | 内部枚举 | 典型触发原因 |
| --- | --- | --- |
| `#SYNTAX!` | `SyntaxError` | JS 语法错误或无效的单元格/区域引用写法 |
| `#REF!` | `RefError` | 引用的表、行、列已被删除，或语义标题名不存在 |
| `#CYCLE!` | `CycleError` | 单元格直接或间接依赖自身（循环引用） |
| `#DIV/0!` | `DivByZero` | 除以 0 或 `AVG` 空集且未处理 |
| `#TYPE!` | `TypeError` | JS 运行时 `TypeError`（如对 `null` 调方法） |
| `#VALUE!` | `ValueError` | 参数类型不合法、返回 `NaN` 等 |
| `#NAME!` | `NameError` | 调用了未定义的变量或函数名（`ReferenceError`） |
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
用户可在文档内编写 ES Module 风格的自定义函数，存入 SQLite `custom_functions` 表，并在任意表格公式中直接调用：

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

- 保存模块时，引擎先在独立测试上下文中校验语法并导出所有 `export function` 符号，挂载到公式沙箱的全局命名空间（支持直接调用 `= calcTax(B2)` 或带模块前缀 `= finance_utils.calcTax(B2)`）。
- 自动检测模块名与内置函数冲突并给出明确提示。
