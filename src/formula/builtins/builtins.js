"use strict";
//
// OusiaSheets built-in formula library.
//
// The host embeds this file as a raw string and evaluates it once per
// QuickJS-ng sandbox as a *global script* (FormulaRuntime.cpp:582). All
// built-ins must therefore be plain top-level declarations: no import /
// export / require / top-level await, no Node or console APIs.
//
// Host contract highlights (FormulaRuntime.cpp):
// - `RangeView` and `FormulaError` are read back from the global object and
//   their `.prototype` is used to create instances *without* running these
//   constructors, so prototypes must not depend on constructor state and the
//   classes must be published as global properties (a bare `class` statement
//   only binds lexically, hence the `var X = class X` form below).
// - `__rangeValues(view)` yields the flat row-major cell values of a view
//   (errors as FormulaError values, blanks as null); `__cellRow`/`__cellCol`
//   report the data row and the column the formula is computed for. They are
//   installed after this script, so they may only be called lazily.
// - `__iferror` / `__iferr` / `__iserror` / `__iserr` / `__ifna` / `__isna`
//   are emitted by the transpiler for the IFERROR family; the ordinary
//   IFERROR… functions below serve direct calls from user modules.
// - `InternalError` means the sandbox ran out of time or memory: every
//   catch re-throws it untouched.
//

// ---------------------------------------------------------------------------
// Error model
// ---------------------------------------------------------------------------

// The host builds its own error objects on FormulaError.prototype without
// calling this constructor, so the prototype must stay stateless. Coercing
// an error (arithmetic, template literal) throws the error itself so that
// error values propagate through user expressions.
var FormulaError = class FormulaError extends Error {
  constructor(code, message = "") {
    super(message);
    this.name = "FormulaError";
    this.code = code;
  }
  valueOf() { throw this; }
  toString() { throw this; }
  [Symbol.toPrimitive]() { throw this; }
};

function __isFatal(e) {
  // Out-of-time / out-of-memory interrupts must never be swallowed.
  return e !== null && typeof e === "object" && e.name === "InternalError";
}

function __throwError(code, message) {
  throw new FormulaError(code, message);
}

// Lookup misses are signalled as #REF! carrying a notFound flag so that the
// NA-aware thunks can tell them apart from real failures.
function __notFound(message) {
  const error = new FormulaError("#REF!", message || "未找到匹配值");
  Object.defineProperty(error, "notFound", { value: true, enumerable: true });
  return error;
}

function __isNotFound(e) {
  return e instanceof FormulaError && e.notFound === true;
}

// ---------------------------------------------------------------------------
// Value coercion helpers
// ---------------------------------------------------------------------------

// A required number: null → 0, booleans → 1/0, numeric text → number.
function __num(x, what) {
  if (typeof x === "number") {
    if (Number.isNaN(x)) __throwError("#VALUE!", (what || "函数") + " 的结果不是有效数字");
    return x;
  }
  if (typeof x === "boolean") return x ? 1 : 0;
  if (x instanceof FormulaError) throw x;
  if (x === null || x === undefined) return 0;
  if (typeof x === "string") {
    const n = Number(x);
    if (Number.isFinite(n)) return n;
    __throwError("#VALUE!", (what || "函数") + " 需要数字参数");
  }
  __throwError("#VALUE!", (what || "函数") + " 需要数字参数");
}

function __int(x, what) {
  return Math.trunc(__num(x, what));
}

// Validates a *computed* number: NaN → #VALUE!, ±Infinity → #DIV/0!.
function __result(n, what) {
  if (typeof n !== "number" || Number.isNaN(n)) {
    __throwError("#VALUE!", (what || "函数") + " 的结果不是有效数字");
  }
  if (!Number.isFinite(n)) {
    __throwError("#DIV/0!", (what || "函数") + " 的结果为无穷大（可能除以了 0）");
  }
  return n;
}

// Removes floating point dust such as 1199.9999999999998 → 1200. 15 digits
// stay below IEEE-754 double precision, so honest values are untouched.
function __snap(n) {
  if (typeof n === "number" && Number.isFinite(n) && n !== 0) {
    return Number(n.toPrecision(15));
  }
  return n;
}

function __pad(n, width) {
  let s = String(n);
  while (s.length < width) s = "0" + s;
  return s;
}

function __formatDateTime(date) {
  return __pad(date.getFullYear(), 4) + "-" + __pad(date.getMonth() + 1, 2) + "-" + __pad(date.getDate(), 2)
    + " " + __pad(date.getHours(), 2) + ":" + __pad(date.getMinutes(), 2) + ":" + __pad(date.getSeconds(), 2);
}

// Text conversion for text functions and joins.
function __text(v) {
  if (v === null || v === undefined) return "";
  const t = typeof v;
  if (t === "string") return v;
  if (t === "number") return String(v);
  if (t === "boolean") return v ? "TRUE" : "FALSE";
  if (v instanceof FormulaError) throw v;
  if (v instanceof Date) {
    if (Number.isNaN(v.getTime())) __throwError("#VALUE!", "无法转换无效的日期");
    return __formatDateTime(v);
  }
  if (t === "object") {
    try {
      const s = JSON.stringify(v);
      return s === undefined ? "" : s;
    } catch (e) {
      if (__isFatal(e)) throw e;
      __throwError("#VALUE!", "无法把该值转换为文本");
    }
  }
  __throwError("#VALUE!", "无法把该值转换为文本");
}

// Condition truthiness: numbers are non-zero, everything else JS truthiness.
function __cond(v) {
  if (v === null || v === undefined) return false;
  if (typeof v === "number") return v !== 0 && !Number.isNaN(v);
  return Boolean(v);
}

function __truthy(v) {
  return __cond(v);
}

function __toDate(v, what) {
  if (v instanceof Date) {
    if (Number.isNaN(v.getTime())) __throwError("#VALUE!", (what || "函数") + " 收到无效的日期");
    return v;
  }
  if (v instanceof FormulaError) throw v;
  if (typeof v === "number") {
    const d = new Date(v);
    if (Number.isNaN(d.getTime())) __throwError("#VALUE!", (what || "函数") + " 收到无效的时间戳");
    return d;
  }
  if (typeof v === "string") {
    const d = new Date(v);
    if (!Number.isNaN(d.getTime())) return d;
    __throwError("#VALUE!", (what || "函数") + " 无法把文本解析为日期");
  }
  __throwError("#VALUE!", (what || "函数") + " 需要日期参数");
}

// ---------------------------------------------------------------------------
// Flattening
// ---------------------------------------------------------------------------

// Walks call arguments: RangeViews contribute their values, arrays flatten
// arbitrarily deep, everything else (including null, blanks and error
// values) is kept — each aggregate decides what to skip and when to throw.
function __flatten(args) {
  const out = [];
  for (let i = 0; i < args.length; ++i) __appendValue(args[i], out, 0);
  return out;
}

function __appendValue(value, out, depth) {
  if (value instanceof RangeView) {
    const values = __rawValues(value);
    for (let i = 0; i < values.length; ++i) out.push(values[i]);
    return;
  }
  if (Array.isArray(value)) {
    if (depth > 50) __throwError("#VALUE!", "数组嵌套过深");
    for (let i = 0; i < value.length; ++i) __appendValue(value[i], out, depth + 1);
    return;
  }
  out.push(value);
}

// ---------------------------------------------------------------------------
// RangeView
// ---------------------------------------------------------------------------

// Lazily fetched, per-instance cache; host instances never run a constructor
// so all state is attached with defineProperty exactly as the contract asks.
function __rawValues(view) {
  let values = view.__ousiaValues;
  if (values === undefined) {
    let fetched;
    if (view.__ousiaEmpty === true) {
      // A user-typed `new RangeView()` has no host table behind it: empty.
      fetched = [];
    } else {
      fetched = __rangeValues(view); // throws #REF! when the table is gone
      if (!Array.isArray(fetched)) __throwError("#TYPE!", "区域取值失败");
    }
    const total = (view.rowCount | 0) * (view.colCount | 0);
    // The table may have shrunk since the range was created: pad with blanks.
    for (let i = fetched.length; i < total; ++i) fetched.push(null);
    values = fetched;
    Object.defineProperty(view, "__ousiaValues", { value: values, writable: true, configurable: true, enumerable: false });
  }
  return values;
}

// Full read: throws the first FormulaError found in the range.
function __checkedValues(view) {
  const values = __rawValues(view);
  if (view.__ousiaClean !== true) {
    for (let i = 0; i < values.length; ++i) {
      const v = values[i];
      if (v instanceof FormulaError) throw v;
    }
    Object.defineProperty(view, "__ousiaClean", { value: true, writable: true, configurable: true, enumerable: false });
  }
  return values;
}

function __receiverValues(receiver) {
  // RangeView → checked flat values; Values/plain array → the array itself.
  return receiver instanceof RangeView ? __checkedValues(receiver) : receiver;
}

function __receiverRaw(receiver) {
  // Like __receiverValues, but error values pass through untouched.
  return receiver instanceof RangeView ? __rawValues(receiver) : receiver;
}

function __toValues(items) {
  const out = new Values();
  for (let i = 0; i < items.length; ++i) out.push(items[i]);
  return out;
}

function __numbersOf(values) {
  const nums = [];
  for (let i = 0; i < values.length; ++i) {
    const v = values[i];
    if (v instanceof FormulaError) throw v;
    if (typeof v === "number" && !Number.isNaN(v)) nums.push(v);
  }
  return nums;
}

function __total(nums) {
  let s = 0;
  for (let i = 0; i < nums.length; ++i) s += nums[i];
  return s;
}

function __flattenInto(items, out, depth) {
  for (let i = 0; i < items.length; ++i) {
    const v = items[i];
    if (v instanceof FormulaError) throw v;
    if (Array.isArray(v)) {
      if (depth > 50) __throwError("#VALUE!", "数组嵌套过深");
      __flattenInto(v, out, depth + 1);
    } else {
      out.push(v);
    }
  }
}

// Aggregation shortcuts shared by RangeView and the Values array subclass.
const __shortcuts = {
  nums() {
    return __toValues(__numbersOf(__receiverValues(this)));
  },
  sum() {
    return __total(__numbersOf(__receiverValues(this)));
  },
  avg() {
    const nums = __numbersOf(__receiverValues(this));
    if (nums.length === 0) __throwError("#DIV/0!", "AVG 参数为空");
    return __total(nums) / nums.length;
  },
  average() {
    return this.avg();
  },
  min() {
    const nums = __numbersOf(__receiverValues(this));
    if (nums.length === 0) return 0;
    let best = nums[0];
    for (let i = 1; i < nums.length; ++i) if (nums[i] < best) best = nums[i];
    return best;
  },
  max() {
    const nums = __numbersOf(__receiverValues(this));
    if (nums.length === 0) return 0;
    let best = nums[0];
    for (let i = 1; i < nums.length; ++i) if (nums[i] > best) best = nums[i];
    return best;
  },
  median() {
    const nums = __numbersOf(__receiverValues(this));
    if (nums.length === 0) __throwError("#VALUE!", "MEDIAN 参数为空");
    const sorted = nums.slice().sort((a, b) => a - b);
    const mid = sorted.length >> 1;
    return sorted.length % 2 === 1 ? sorted[mid] : (sorted[mid - 1] + sorted[mid]) / 2;
  },
  count() {
    return __numbersOf(__receiverValues(this)).length;
  },
  countNums() {
    return __numbersOf(__receiverValues(this)).length;
  },
  countA() {
    const values = __receiverValues(this);
    let n = 0;
    for (let i = 0; i < values.length; ++i) {
      const v = values[i];
      if (v instanceof FormulaError) throw v;
      if (v !== null && v !== undefined) ++n;
    }
    return n;
  },
  unique() {
    const values = __receiverValues(this);
    const seen = new Set();
    const out = new Values();
    for (let i = 0; i < values.length; ++i) {
      const v = values[i];
      if (v instanceof FormulaError) throw v;
      if (!seen.has(v)) {
        seen.add(v);
        out.push(v);
      }
    }
    return out;
  },
  compact() {
    const values = __receiverValues(this);
    const out = new Values();
    for (let i = 0; i < values.length; ++i) {
      const v = values[i];
      if (v instanceof FormulaError) throw v;
      if (v !== null && v !== undefined && v !== "") out.push(v);
    }
    return out;
  },
  first() {
    const values = __receiverRaw(this);
    for (let i = 0; i < values.length; ++i) {
      const v = values[i];
      if (v instanceof FormulaError) throw v;
      if (v !== null && v !== undefined) return v;
    }
    return null;
  },
  last() {
    const values = __receiverRaw(this);
    for (let i = values.length - 1; i >= 0; --i) {
      const v = values[i];
      if (v instanceof FormulaError) throw v;
      if (v !== null && v !== undefined) return v;
    }
    return null;
  },
  join(sep) {
    const values = __receiverValues(this);
    const separator = sep === undefined ? "," : __text(sep);
    const parts = new Array(values.length);
    for (let i = 0; i < values.length; ++i) {
      const v = values[i];
      if (v instanceof FormulaError) throw v;
      parts[i] = __text(v);
    }
    return parts.join(separator);
  },
  toString() {
    return this.join(",");
  },
  at(index) {
    const values = __receiverRaw(this);
    let i = Math.trunc(Number(index));
    if (Number.isNaN(i)) i = 0;
    if (i < 0) i += values.length;
    if (i < 0 || i >= values.length) return null;
    return values[i];
  },
  slice(start, end) {
    const values = __receiverRaw(this);
    return __toValues(Array.prototype.slice.call(values, start, end));
  },
  includes(v) {
    const values = __receiverValues(this);
    for (let i = 0; i < values.length; ++i) {
      const x = values[i];
      if (x instanceof FormulaError) throw x;
      if (x === v || (typeof x === "number" && typeof v === "number" && Number.isNaN(x) && Number.isNaN(v))) return true;
    }
    return false;
  },
  indexOf(v) {
    const values = __receiverValues(this);
    for (let i = 0; i < values.length; ++i) {
      const x = values[i];
      if (x instanceof FormulaError) throw x;
      if (x === v) return i;
    }
    return -1;
  },
  sort(cmp) {
    // Call the Array builtin explicitly: Values.prototype.sort *is* this
    // shortcut, so a plain copy.sort(cmp) would recurse forever.
    const copy = __toValues(__receiverValues(this));
    return Array.prototype.sort.call(copy, typeof cmp === "function" ? cmp : undefined);
  },
  reverse() {
    return Array.prototype.reverse.call(__toValues(__receiverValues(this)));
  },
  concat(...others) {
    const out = __toValues(__receiverValues(this));
    for (let i = 0; i < others.length; ++i) {
      const other = others[i];
      if (other instanceof RangeView) {
        const values = __checkedValues(other);
        for (let j = 0; j < values.length; ++j) out.push(values[j]);
      } else if (Array.isArray(other)) {
        for (let j = 0; j < other.length; ++j) out.push(other[j]);
      } else {
        out.push(other);
      }
    }
    return out;
  },
  keys() {
    const total = this.length;
    const indices = new Array(total);
    for (let i = 0; i < total; ++i) indices[i] = i;
    return indices[Symbol.iterator]();
  },
  entries() {
    const values = __receiverValues(this);
    const pairs = [];
    for (let i = 0; i < values.length; ++i) {
      const v = values[i];
      if (v instanceof FormulaError) throw v;
      pairs.push([i, v]);
    }
    return pairs[Symbol.iterator]();
  },
  toArray() {
    const values = __receiverValues(this);
    const out = new Array(values.length);
    for (let i = 0; i < values.length; ++i) out[i] = values[i];
    return out;
  },
};

// The Values array subclass: Array.isArray stays true and every method that
// returns an array returns a Values again (via the Array species).
var Values = class Values extends Array {};

// Row-major proxy over a host range. Host instances carry their own
// rowCount/colCount; the constructor only serves a user-typed new RangeView().
var RangeView = class RangeView {
  constructor() {
    // Marks instances the constructor did build: they have no host table
    // behind them and simply behave as an empty view.
    Object.defineProperty(this, "__ousiaEmpty", { value: true, configurable: true });
    Object.defineProperty(this, "rowCount", { value: 0, writable: true, configurable: true, enumerable: true });
    Object.defineProperty(this, "colCount", { value: 0, writable: true, configurable: true, enumerable: true });
  }
  get length() {
    return (this.rowCount | 0) * (this.colCount | 0);
  }
  cell(r, c) {
    if (!Number.isInteger(r) || !Number.isInteger(c)) __throwError("#VALUE!", "cell 需要整数坐标");
    const rows = this.rowCount | 0;
    const cols = this.colCount | 0;
    if (r < 0 || r >= rows || c < 0 || c >= cols) return null;
    return __rawValues(this)[r * cols + c];
  }
  *[Symbol.iterator]() {
    const values = __checkedValues(this);
    for (let i = 0; i < values.length; ++i) yield values[i];
  }
  get rows() {
    const cols = this.colCount | 0;
    const values = __checkedValues(this);
    const out = new Array(this.rowCount | 0);
    for (let r = 0; r < out.length; ++r) out[r] = values.slice(r * cols, r * cols + cols);
    return out;
  }
  get cols() {
    const rows = this.rowCount | 0;
    const cols = this.colCount | 0;
    const values = __checkedValues(this);
    const out = new Array(cols);
    for (let c = 0; c < cols; ++c) {
      const col = new Array(rows);
      for (let r = 0; r < rows; ++r) col[r] = values[r * cols + c];
      out[c] = col;
    }
    return out;
  }
  map(fn) {
    if (typeof fn !== "function") __throwError("#TYPE!", "map 需要一个函数");
    const values = __rawValues(this);
    const out = new Values();
    for (let i = 0; i < values.length; ++i) out.push(fn(values[i], i, this));
    return out;
  }
  filter(fn) {
    if (typeof fn !== "function") __throwError("#TYPE!", "filter 需要一个函数");
    const values = __rawValues(this);
    const out = new Values();
    for (let i = 0; i < values.length; ++i) {
      if (fn(values[i], i, this)) out.push(values[i]);
    }
    return out;
  }
  reduce(fn, initialValue) {
    if (typeof fn !== "function") __throwError("#TYPE!", "reduce 需要一个函数");
    const values = __rawValues(this);
    let acc;
    let start;
    if (arguments.length >= 2) {
      acc = initialValue;
      start = 0;
    } else {
      if (values.length === 0) __throwError("#VALUE!", "不能对空区域做 reduce");
      acc = values[0];
      start = 1;
    }
    for (let i = start; i < values.length; ++i) acc = fn(acc, values[i], i, this);
    return acc;
  }
  flat(depth) {
    const values = __checkedValues(this);
    const out = new Values();
    __flattenInto(values, out, typeof depth === "number" ? Math.max(0, depth) : 1);
    return out;
  }
  find(fn) {
    if (typeof fn !== "function") __throwError("#TYPE!", "find 需要一个函数");
    const values = __rawValues(this);
    for (let i = 0; i < values.length; ++i) {
      if (fn(values[i], i, this)) return values[i];
    }
    return null;
  }
  findIndex(fn) {
    if (typeof fn !== "function") __throwError("#TYPE!", "findIndex 需要一个函数");
    const values = __rawValues(this);
    for (let i = 0; i < values.length; ++i) {
      if (fn(values[i], i, this)) return i;
    }
    return -1;
  }
  findLast(fn) {
    if (typeof fn !== "function") __throwError("#TYPE!", "findLast 需要一个函数");
    const values = __rawValues(this);
    for (let i = values.length - 1; i >= 0; --i) {
      if (fn(values[i], i, this)) return values[i];
    }
    return null;
  }
  some(fn) {
    if (typeof fn !== "function") __throwError("#TYPE!", "some 需要一个函数");
    const values = __rawValues(this);
    for (let i = 0; i < values.length; ++i) {
      if (fn(values[i], i, this)) return true;
    }
    return false;
  }
  every(fn) {
    if (typeof fn !== "function") __throwError("#TYPE!", "every 需要一个函数");
    const values = __rawValues(this);
    for (let i = 0; i < values.length; ++i) {
      if (!fn(values[i], i, this)) return false;
    }
    return true;
  }
  forEach(fn) {
    if (typeof fn !== "function") __throwError("#TYPE!", "forEach 需要一个函数");
    const values = __rawValues(this);
    for (let i = 0; i < values.length; ++i) fn(values[i], i, this);
  }
};

Object.assign(RangeView.prototype, __shortcuts);
Object.assign(Values.prototype, __shortcuts);

// ---------------------------------------------------------------------------
// IFERROR-family thunks (emitted by the transpiler) and direct forms
// ---------------------------------------------------------------------------

// Division by zero does not throw in JavaScript: it yields Infinity or NaN,
// which only becomes #DIV/0! / #VALUE! when the host stores the result. The
// IFERROR family has to see it as the error it turns into, so the number is
// raised here as that error.
function __isNotFinite(value) {
  return typeof value === "number" && !Number.isFinite(value);
}

function __raiseNotFinite(value) {
  if (__isNotFinite(value)) {
    if (Number.isNaN(value)) __throwError("#VALUE!", "结果不是有效数字");
    __throwError("#DIV/0!", "除以零");
  }
  return value;
}

function __iferror(f, g) {
  try {
    return __raiseNotFinite(f());
  } catch (e) {
    if (__isFatal(e)) throw e;
    return g();
  }
}

function __iferr(f, g) {
  try {
    return __raiseNotFinite(f());
  } catch (e) {
    if (__isFatal(e)) throw e;
    // Excel ISERR semantics: every failure rescues the fallback except a
    // notFound miss (that is what the NA family is for).
    if (!__isNotFound(e)) return g();
    throw e;
  }
}

function __iserror(f) {
  try {
    return __isNotFinite(f());
  } catch (e) {
    if (__isFatal(e)) throw e;
    return true;
  }
}

function __iserr(f) {
  try {
    return __isNotFinite(f());
  } catch (e) {
    if (__isFatal(e)) throw e;
    return !__isNotFound(e);
  }
}

function __ifna(f, g) {
  try {
    return f();
  } catch (e) {
    if (__isFatal(e)) throw e;
    if (__isNotFound(e)) return g();
    throw e;
  }
}

function __isna(f) {
  try {
    f();
    return false;
  } catch (e) {
    if (__isFatal(e)) throw e;
    if (!__isNotFound(e)) throw e; // NA thunks only handle notFound misses
    return true;
  }
}

// Direct-call forms for user modules: a function argument is evaluated in a
// try, otherwise a FormulaError *value* is treated as the error.
function IFERROR(value, fallback) {
  if (typeof value === "function") return __iferror(value, () => fallback);
  return value instanceof FormulaError || __isNotFinite(value) ? fallback : value;
}

function IFERR(value, fallback) {
  if (typeof value === "function") return __iferr(value, () => fallback);
  return (value instanceof FormulaError && !__isNotFound(value)) || __isNotFinite(value) ? fallback : value;
}

function ISERROR(value) {
  if (typeof value === "function") return __iserror(value);
  return value instanceof FormulaError || __isNotFinite(value);
}

function ISERR(value) {
  if (typeof value === "function") return __iserr(value);
  return (value instanceof FormulaError && !__isNotFound(value)) || __isNotFinite(value);
}

function IFNA(value, fallback) {
  if (typeof value === "function") return __ifna(value, () => fallback);
  return __isNotFound(value) ? fallback : value;
}

function ISNA(value) {
  if (typeof value === "function") return __isna(value);
  return __isNotFound(value);
}

// ---------------------------------------------------------------------------
// Math & statistics
// ---------------------------------------------------------------------------

function SUM(...args) {
  return __total(__numbersOf(__flatten(args)));
}

function AVERAGE(...args) {
  const nums = __numbersOf(__flatten(args));
  if (nums.length === 0) __throwError("#DIV/0!", "AVG 参数为空");
  return __total(nums) / nums.length;
}

function MIN(...args) {
  const nums = __numbersOf(__flatten(args));
  if (nums.length === 0) return 0;
  let best = nums[0];
  for (let i = 1; i < nums.length; ++i) if (nums[i] < best) best = nums[i];
  return best;
}

function MAX(...args) {
  const nums = __numbersOf(__flatten(args));
  if (nums.length === 0) return 0;
  let best = nums[0];
  for (let i = 1; i < nums.length; ++i) if (nums[i] > best) best = nums[i];
  return best;
}

function MEDIAN(...args) {
  const nums = __numbersOf(__flatten(args));
  if (nums.length === 0) __throwError("#VALUE!", "MEDIAN 参数为空");
  const sorted = nums.slice().sort((a, b) => a - b);
  const mid = sorted.length >> 1;
  return sorted.length % 2 === 1 ? sorted[mid] : (sorted[mid - 1] + sorted[mid]) / 2;
}

function STDEV(...args) {
  const nums = __numbersOf(__flatten(args));
  if (nums.length < 2) __throwError("#DIV/0!", "STDEV 至少需要两个数字");
  const mean = __total(nums) / nums.length;
  let squares = 0;
  for (let i = 0; i < nums.length; ++i) squares += (nums[i] - mean) * (nums[i] - mean);
  return Math.sqrt(squares / (nums.length - 1));
}

function COUNT(...args) {
  return __numbersOf(__flatten(args)).length;
}

function COUNTA(...args) {
  let n = 0;
  for (const v of __flatten(args)) {
    if (v instanceof FormulaError) throw v;
    if (v !== null && v !== undefined) ++n;
  }
  return n;
}

// ---------------------------------------------------------------------------
// Criteria (COUNTIF / SUMIF / SUMIFS)
// ---------------------------------------------------------------------------

// Loose spreadsheet equality: 5 matches "5", booleans only match booleans.
function __looseEq(a, b) {
  if (a instanceof FormulaError || b instanceof FormulaError) return a === b;
  if (a === null || a === undefined) return b === null || b === undefined;
  if (b === null || b === undefined) return false;
  if (typeof a === "boolean" || typeof b === "boolean") return typeof a === "boolean" && typeof b === "boolean" && a === b;
  if (typeof a === "number" && typeof b === "number") return a === b;
  if (typeof a === "string" && typeof b === "string") return a === b;
  if (typeof a === "number" && typeof b === "string") {
    const n = Number(b);
    return Number.isFinite(n) && n === a;
  }
  if (typeof a === "string" && typeof b === "number") {
    const n = Number(a);
    return Number.isFinite(n) && n === b;
  }
  if (a instanceof Date && b instanceof Date) return +a === +b;
  return a === b;
}

// The numeric value of a cell for comparisons, or null when incomparable.
function __numericOf(v) {
  if (typeof v === "number") return Number.isNaN(v) ? null : v;
  if (typeof v === "string" && v.trim() !== "") {
    const n = Number(v);
    if (Number.isFinite(n)) return n;
  }
  return null;
}

// Loose ordering for approximate lookups: numbers compare numerically,
// everything else by its text form.
function __cmpLoose(a, b) {
  if (typeof a === "number" && typeof b === "number") return a < b ? -1 : a > b ? 1 : 0;
  const sa = __text(a);
  const sb = __text(b);
  return sa < sb ? -1 : sa > sb ? 1 : 0;
}

function __escapeRegexChar(c) {
  return c.replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
}

function __hasWildcard(s) {
  for (let i = 0; i < s.length; ++i) {
    const c = s[i];
    if (c === "~") {
      ++i;
    } else if (c === "*" || c === "?") {
      return true;
    }
  }
  return false;
}

// * = any run, ? = one character, ~x = literal x.
function __wildcardRegex(pattern) {
  let source = "";
  for (let i = 0; i < pattern.length; ++i) {
    const c = pattern[i];
    if (c === "~") {
      const next = pattern[i + 1];
      if (next === "*" || next === "?" || next === "~") {
        source += __escapeRegexChar(next);
        ++i;
      } else {
        source += __escapeRegexChar(c);
      }
    } else if (c === "*") {
      source += "[\\s\\S]*";
    } else if (c === "?") {
      source += "[\\s\\S]";
    } else {
      source += __escapeRegexChar(c);
    }
  }
  try {
    return new RegExp("^(?:" + source + ")$");
  } catch (e) {
    if (__isFatal(e)) throw e;
    __throwError("#VALUE!", "无效的通配符模式");
  }
}

// Compiles a COUNTIF-style criterion into a predicate over cell values.
function __criteria(crit) {
  if (typeof crit === "function") return crit;
  if (crit instanceof FormulaError) throw crit;
  if (crit === null || crit === undefined) return (v) => v === null || v === undefined;
  if (typeof crit === "boolean") return (v) => typeof v === "boolean" && v === crit;
  if (crit instanceof Date) return (v) => v instanceof Date && +v === +crit;

  const text = String(crit);
  let op = null;
  const operators = ["<=", ">=", "<>", "<", ">", "="];
  for (let i = 0; i < operators.length; ++i) {
    if (text.startsWith(operators[i])) {
      op = operators[i];
      break;
    }
  }
  if (op === null) {
    // A tilde can also just escape a literal * ? ~, so any of the three
    // characters means the pattern needs wildcard (unescaping) semantics.
    if (__hasWildcard(text) || text.indexOf("~") >= 0) {
      const re = __wildcardRegex(text);
      return (v) => v !== null && v !== undefined && typeof v !== "boolean" && re.test(__text(v));
    }
    return (v) => __looseEq(v, crit);
  }
  const rest = text.slice(op.length);
  const n = Number(rest);
  const numeric = rest.trim() !== "" && Number.isFinite(n);
  if (op === "=") {
    return numeric ? (v) => __looseEq(v, n) : (v) => __looseEq(v, rest);
  }
  if (op === "<>") {
    return (v) => {
      if (v === null || v === undefined) return true;
      return numeric ? !(__numericOf(v) === n) : !__looseEq(v, rest);
    };
  }
  if (numeric) {
    return (v) => {
      const m = __numericOf(v);
      if (m === null) return false;
      if (op === ">") return m > n;
      if (op === ">=") return m >= n;
      if (op === "<") return m < n;
      return m <= n;
    };
  }
  return (v) => {
    if (v === null || v === undefined) return false;
    const s = __text(v);
    if (op === ">") return s > rest;
    if (op === ">=") return s >= rest;
    if (op === "<") return s < rest;
    return s <= rest;
  };
}

function COUNTIF(range, criteria) {
  const pred = __criteria(criteria);
  let count = 0;
  for (const v of __flatten([range])) {
    if (v instanceof FormulaError) throw v;
    if (pred(v)) ++count;
  }
  return count;
}

function SUMIF(range, criteria, sumRange) {
  const pred = __criteria(criteria);
  const values = __flatten([range]);
  const targets = sumRange === undefined ? values : __flatten([sumRange]);
  let total = 0;
  for (let i = 0; i < values.length; ++i) {
    const v = values[i];
    if (v instanceof FormulaError) throw v;
    if (!pred(v)) continue;
    const t = i < targets.length ? targets[i] : null;
    if (t instanceof FormulaError) throw t;
    if (typeof t === "number" && !Number.isNaN(t)) total += t;
  }
  return total;
}

function SUMIFS(sumRange, ...rest) {
  if (rest.length < 2 || rest.length % 2 !== 0) __throwError("#VALUE!", "SUMIFS 需要成对的区域和条件");
  const targets = __flatten([sumRange]);
  const checks = [];
  for (let i = 0; i < rest.length; i += 2) {
    const values = __flatten([rest[i]]);
    if (values.length !== targets.length) __throwError("#VALUE!", "SUMIFS 的区域大小不一致");
    checks.push([values, __criteria(rest[i + 1])]);
  }
  let total = 0;
  for (let i = 0; i < targets.length; ++i) {
    const t = targets[i];
    if (t instanceof FormulaError) throw t;
    let keep = true;
    for (let c = 0; c < checks.length; ++c) {
      const v = checks[c][0][i];
      if (v instanceof FormulaError) throw v;
      if (!checks[c][1](v)) {
        keep = false;
        break;
      }
    }
    if (keep && typeof t === "number" && !Number.isNaN(t)) total += t;
  }
  return total;
}

// ---------------------------------------------------------------------------
// Rounding & arithmetic
// ---------------------------------------------------------------------------

// Half away from zero, tolerant of binary noise: 1.005 and 2.675 really do
// round to 1.01 / 2.68 because the nudge cancels the representation error.
function __roundHalfAway(x, digits) {
  let d = digits;
  if (d > 15) d = 15;
  if (d < -15) d = -15;
  const scale = Math.pow(10, d);
  const nudged = Math.abs(x) * scale * (1 + Number.EPSILON);
  if (!Number.isFinite(nudged)) return x; // far beyond the digits being rounded
  return __snap((x < 0 ? -1 : 1) * Math.round(nudged) / scale);
}

function ROUND(x, digits) {
  const d = digits === undefined || digits === null ? 0 : Math.trunc(__num(digits, "ROUND"));
  return __roundHalfAway(__num(x, "ROUND"), d);
}

function FLOOR(x, significance) {
  const v = __num(x, "FLOOR");
  const s = significance === undefined || significance === null ? 1 : __num(significance, "FLOOR");
  if (s === 0) __throwError("#DIV/0!", "FLOOR 的步长不能为 0");
  // Step semantics stay exact for negative significance: the result is the
  // largest multiple of s that is ≤ v.
  return __snap(s * Math.floor(__snap(v / Math.abs(s))));
}

function CEILING(x, significance) {
  const v = __num(x, "CEILING");
  const s = significance === undefined || significance === null ? 1 : __num(significance, "CEILING");
  if (s === 0) __throwError("#DIV/0!", "CEILING 的步长不能为 0");
  return __snap(s * Math.ceil(__snap(v / Math.abs(s))));
}

function ABS(x) {
  return Math.abs(__num(x, "ABS"));
}

function POWER(a, b) {
  return __result(Math.pow(__num(a, "POWER"), __num(b, "POWER")), "POWER");
}

function SQRT(x) {
  const n = __num(x, "SQRT");
  if (n < 0) __throwError("#VALUE!", "SQRT 不能对负数开平方");
  return __result(Math.sqrt(n), "SQRT");
}

// Sign follows the divisor (Excel MOD), not JavaScript remainder.
function MOD(a, b) {
  const x = __num(a, "MOD");
  const y = __num(b, "MOD");
  if (y === 0) __throwError("#DIV/0!", "MOD 的除数不能为 0");
  return __snap(x - y * Math.floor(__snap(x / y)));
}

function RAND() {
  return Math.random();
}

function RANDBETWEEN(a, b) {
  let lo = Math.ceil(__num(a, "RANDBETWEEN"));
  let hi = Math.floor(__num(b, "RANDBETWEEN"));
  if (lo > hi) {
    const t = lo;
    lo = hi;
    hi = t;
  }
  return __result(lo + Math.floor(Math.random() * (hi - lo + 1)), "RANDBETWEEN");
}

// ---------------------------------------------------------------------------
// Logic
// ---------------------------------------------------------------------------

function IF(cond, ifTrue, ifFalse) {
  if (arguments.length < 2) __throwError("#VALUE!", "IF 至少需要条件和真值两个参数");
  if (__cond(cond)) return ifTrue;
  return arguments.length >= 3 ? ifFalse : false;
}

function IFS(...args) {
  if (args.length < 2) __throwError("#VALUE!", "IFS 需要成对的条件和值");
  let count = args.length;
  let fallback;
  let hasFallback = false;
  if (count % 2 === 1) {
    fallback = args[count - 1];
    hasFallback = true;
    --count;
  }
  for (let i = 0; i + 1 < count; i += 2) {
    if (__cond(args[i])) return args[i + 1];
  }
  if (hasFallback) return fallback;
  __throwError("#VALUE!", "IFS 没有满足的条件");
}

function SWITCH(expr, ...rest) {
  if (rest.length === 0) __throwError("#VALUE!", "SWITCH 需要比较值或默认值");
  let count = rest.length;
  let fallback;
  let hasFallback = false;
  if (count % 2 === 1) {
    fallback = rest[count - 1];
    hasFallback = true;
    --count;
  }
  for (let i = 0; i + 1 < count; i += 2) {
    if (__looseEq(expr, rest[i])) return rest[i + 1];
  }
  if (hasFallback) return fallback;
  __throwError("#VALUE!", "SWITCH 没有匹配的分支");
}

function AND(...args) {
  let saw = false;
  let result = true;
  for (const v of __flatten(args)) {
    if (v === null || v === undefined) continue;
    if (v instanceof FormulaError) throw v;
    saw = true;
    if (!__truthy(v)) result = false;
  }
  if (!saw) __throwError("#VALUE!", "AND 没有可用的参数");
  return result;
}

function OR(...args) {
  let saw = false;
  let result = false;
  for (const v of __flatten(args)) {
    if (v === null || v === undefined) continue;
    if (v instanceof FormulaError) throw v;
    saw = true;
    if (__truthy(v)) result = true;
  }
  if (!saw) __throwError("#VALUE!", "OR 没有可用的参数");
  return result;
}

function NOT(x) {
  return !__truthy(x === undefined ? null : x);
}

function ISBLANK(v) {
  return v === null || v === undefined;
}

function ISNUMBER(v) {
  return typeof v === "number" && !Number.isNaN(v);
}

function ISTEXT(v) {
  return typeof v === "string";
}

const __MISSING = { ousiaMissing: true };

function __firstNonBlank(v, depth) {
  if (v instanceof RangeView) {
    const values = __rawValues(v);
    for (let i = 0; i < values.length; ++i) {
      const item = values[i];
      if (item === null || item === undefined) continue;
      if (Array.isArray(item)) {
        const found = __firstNonBlank(item, depth + 1);
        if (found !== __MISSING) return found;
        continue;
      }
      // An error value is not blank: hand it over untouched.
      return item;
    }
    return __MISSING;
  }
  if (Array.isArray(v)) {
    if (depth > 50) __throwError("#VALUE!", "数组嵌套过深");
    for (let i = 0; i < v.length; ++i) {
      const found = __firstNonBlank(v[i], depth + 1);
      if (found !== __MISSING) return found;
    }
    return __MISSING;
  }
  return v === null || v === undefined ? __MISSING : v;
}

function COALESCE(...args) {
  for (let i = 0; i < args.length; ++i) {
    const found = __firstNonBlank(args[i], 0);
    if (found !== __MISSING) return found;
  }
  return null;
}

// ---------------------------------------------------------------------------
// Lookup
// ---------------------------------------------------------------------------

// RangeView / 2-D array / array of arrays → row-major matrix of cells.
// A 1-D array is treated as a single column.
function __asRows(range, what) {
  if (range instanceof RangeView) {
    const values = __checkedValues(range);
    const rows = range.rowCount | 0;
    const cols = range.colCount | 0;
    const out = new Array(rows);
    for (let r = 0; r < rows; ++r) out[r] = values.slice(r * cols, r * cols + cols);
    return out;
  }
  if (Array.isArray(range)) {
    if (range.length === 0) return [];
    let allArrays = true;
    for (let i = 0; i < range.length; ++i) {
      if (!Array.isArray(range[i])) {
        allArrays = false;
        break;
      }
    }
    if (allArrays) {
      let width = 0;
      for (let i = 0; i < range.length; ++i) {
        if (range[i].length > width) width = range[i].length;
      }
      const out = new Array(range.length);
      for (let i = 0; i < range.length; ++i) {
        const row = range[i].slice();
        while (row.length < width) row.push(null);
        out[i] = row;
      }
      return out;
    }
    const out = new Array(range.length);
    for (let i = 0; i < range.length; ++i) out[i] = [range[i]];
    return out;
  }
  __throwError("#VALUE!", (what || "函数") + " 需要区域参数");
}

function VLOOKUP(key, range, colIndex, exact) {
  const rows = __asRows(range, "VLOOKUP");
  if (rows.length === 0 || rows[0].length === 0) throw __notFound("VLOOKUP 未找到匹配值");
  const width = rows[0].length;
  const col = __int(colIndex, "VLOOKUP");
  if (col < 1 || col > width) throw __notFound("VLOOKUP 的列号超出区域范围");
  let hit = -1;
  if (__truthy(exact)) {
    for (let r = 0; r < rows.length; ++r) {
      const v = rows[r][0];
      if (v instanceof FormulaError) throw v;
      if (__looseEq(v, key)) {
        hit = r;
        break;
      }
    }
  } else {
    let bestValue = null;
    for (let r = 0; r < rows.length; ++r) {
      const v = rows[r][0];
      if (v === null || v === undefined) continue;
      if (v instanceof FormulaError) throw v;
      if (__cmpLoose(v, key) <= 0 && (hit < 0 || __cmpLoose(v, bestValue) >= 0)) {
        hit = r;
        bestValue = v;
      }
    }
  }
  if (hit < 0) throw __notFound("VLOOKUP 未找到匹配值");
  const value = rows[hit][col - 1];
  if (value instanceof FormulaError) throw value;
  return value === undefined ? null : value;
}

function HLOOKUP(key, range, rowIndex, exact) {
  const rows = __asRows(range, "HLOOKUP");
  if (rows.length === 0 || rows[0].length === 0) throw __notFound("HLOOKUP 未找到匹配值");
  const height = rows.length;
  const row = __int(rowIndex, "HLOOKUP");
  if (row < 1 || row > height) throw __notFound("HLOOKUP 的行号超出区域范围");
  let hit = -1;
  let bestValue = null;
  const firstRow = rows[0];
  const exactMode = __truthy(exact);
  for (let c = 0; c < firstRow.length; ++c) {
    const v = firstRow[c];
    if (v === null || v === undefined) continue;
    if (v instanceof FormulaError) throw v;
    if (exactMode) {
      if (__looseEq(v, key)) {
        hit = c;
        break;
      }
    } else if (__cmpLoose(v, key) <= 0 && (hit < 0 || __cmpLoose(v, bestValue) >= 0)) {
      hit = c;
      bestValue = v;
    }
  }
  if (hit < 0) throw __notFound("HLOOKUP 未找到匹配值");
  const value = rows[row - 1][hit];
  if (value instanceof FormulaError) throw value;
  return value === undefined ? null : value;
}

// Shared matcher for XLOOKUP / MATCH. mode: 0 exact, -1 exact or next
// smaller, 1 exact or next larger, 2 wildcard. direction: 1 first→last,
// -1 last→first. Returns the 0-based index or -1.
function __findMatch(values, key, mode, direction) {
  const forward = direction >= 0;
  const count = values.length;
  const wildcard = mode === 2 ? __wildcardRegex(__text(key)) : null;
  let approx = -1;
  let approxValue = null;
  for (let i = 0; i < count; ++i) {
    const idx = forward ? i : count - 1 - i;
    const v = values[idx];
    if (v instanceof FormulaError) throw v;
    if (mode === 0) {
      if (__looseEq(v, key)) return idx;
      continue;
    }
    if (mode === 2) {
      if (v !== null && v !== undefined && typeof v !== "boolean" && wildcard.test(__text(v))) return idx;
      continue;
    }
    if (v === null || v === undefined) continue;
    if (__looseEq(v, key)) return idx;
    const cmp = __cmpLoose(v, key);
    if (mode === -1 && cmp <= 0) {
      if (approx < 0 || __cmpLoose(v, approxValue) >= 0) {
        approx = idx;
        approxValue = v;
      }
    } else if (mode === 1 && cmp >= 0) {
      if (approx < 0 || __cmpLoose(v, approxValue) <= 0) {
        approx = idx;
        approxValue = v;
      }
    }
  }
  return approx;
}

function XLOOKUP(key, lookupRange, returnRange, ifNotFound, matchMode, searchMode) {
  const lookups = __flatten([lookupRange]);
  const returns = __flatten([returnRange]);
  if (lookups.length !== returns.length) __throwError("#VALUE!", "XLOOKUP 的查找区域和返回区域大小不一致");
  const mode = matchMode === undefined || matchMode === null ? 0 : __int(matchMode, "XLOOKUP");
  if (mode !== 0 && mode !== 1 && mode !== -1 && mode !== 2) __throwError("#VALUE!", "XLOOKUP 不支持该匹配模式");
  const direction = searchMode === undefined || searchMode === null ? 1 : __int(searchMode, "XLOOKUP");
  const hit = __findMatch(lookups, key, mode, direction);
  if (hit < 0) {
    if (ifNotFound !== undefined) {
      return typeof ifNotFound === "function" ? ifNotFound() : ifNotFound;
    }
    throw __notFound("XLOOKUP 未找到匹配值");
  }
  const value = returns[hit];
  if (value instanceof FormulaError) throw value;
  return value === undefined ? null : value;
}

function INDEX(range, row, col) {
  const rows = __asRows(range, "INDEX");
  const height = rows.length;
  const width = height > 0 ? rows[0].length : 0;
  const r = __int(row, "INDEX");
  if (r < 1) throw __notFound("INDEX 的行号超出区域范围");
  let target;
  if (col === undefined || col === null) {
    if (width === 1) {
      if (r > height) throw __notFound("INDEX 的行号超出区域范围");
      target = [r - 1, 0];
    } else {
      if (r > height * width) throw __notFound("INDEX 的序号超出区域范围");
      target = [Math.floor((r - 1) / width), (r - 1) % width];
    }
  } else {
    const c = __int(col, "INDEX");
    if (r > height || c < 1 || c > width) throw __notFound("INDEX 的行号或列号超出区域范围");
    target = [r - 1, c - 1];
  }
  const value = rows[target[0]][target[1]];
  if (value instanceof FormulaError) throw value;
  return value === undefined ? null : value;
}

function MATCH(key, range, matchMode) {
  const values = __flatten([range]);
  const mode = matchMode === undefined || matchMode === null ? 0 : __int(matchMode, "MATCH");
  if (mode !== 0 && mode !== 1 && mode !== -1 && mode !== 2) __throwError("#VALUE!", "MATCH 不支持该匹配模式");
  const hit = __findMatch(values, key, mode, 1);
  if (hit < 0) throw __notFound("MATCH 未找到匹配值");
  return hit + 1;
}

function ROW() {
  if (arguments.length > 0) __throwError("#VALUE!", "ROW 不支持带参数");
  return __cellRow();
}

function COL() {
  if (arguments.length > 0) __throwError("#VALUE!", "COL 不支持带参数");
  return __cellCol();
}

function ROWS(x) {
  if (x instanceof RangeView) return x.rowCount | 0;
  if (Array.isArray(x)) return x.length;
  __throwError("#VALUE!", "ROWS 需要区域或数组参数");
}

function COLS(x) {
  if (x instanceof RangeView) return x.colCount | 0;
  if (Array.isArray(x)) {
    if (x.length === 0) return 0;
    return Array.isArray(x[0]) ? x[0].length : 1;
  }
  __throwError("#VALUE!", "COLS 需要区域或数组参数");
}

// ALL(B:B) never gets here: the transpiler turns it into a whole-column
// reference that keeps the header and footer rows. Whatever does was not a
// whole-column reference.
function ALL(x) {
  __throwError("#VALUE!", "ALL 只接受整列区域，如 ALL(B:B)");
}

// ---------------------------------------------------------------------------
// Text
// ---------------------------------------------------------------------------

function CONCAT(...args) {
  let out = "";
  for (const v of __flatten(args)) out += __text(v);
  return out;
}

function TEXTJOIN(sep, ignoreEmpty, ...args) {
  const separator = sep === undefined ? "" : __text(sep);
  const skipEmpty = ignoreEmpty === undefined ? true : __truthy(ignoreEmpty);
  const parts = [];
  for (const v of __flatten(args)) {
    const s = __text(v);
    if (skipEmpty && s === "") continue;
    parts.push(s);
  }
  return parts.join(separator);
}

function LEFT(s, n) {
  const text = __text(s);
  const count = n === undefined || n === null ? 1 : __int(n, "LEFT");
  if (count < 0) __throwError("#VALUE!", "LEFT 的字符数不能为负");
  return text.slice(0, count);
}

function RIGHT(s, n) {
  const text = __text(s);
  const count = n === undefined || n === null ? 1 : __int(n, "RIGHT");
  if (count < 0) __throwError("#VALUE!", "RIGHT 的字符数不能为负");
  return count === 0 ? "" : text.slice(-count);
}

function MID(s, start, n) {
  const text = __text(s);
  const from = __int(start, "MID");
  const count = __int(n, "MID");
  if (from < 1) __throwError("#VALUE!", "MID 的起始位置从 1 开始");
  if (count < 0) __throwError("#VALUE!", "MID 的字符数不能为负");
  return text.slice(from - 1, from - 1 + count);
}

function LEN(s) {
  return __text(s).length;
}

function TRIM(s) {
  // Excel semantics: trim the ends and collapse runs of spaces.
  return __text(s).replace(/ +/g, " ").trim();
}

function UPPER(s) {
  return __text(s).toUpperCase();
}

function LOWER(s) {
  return __text(s).toLowerCase();
}

function REPLACE(s, start, count, newText) {
  const text = __text(s);
  const from = __int(start, "REPLACE");
  const n = __int(count, "REPLACE");
  const replacement = __text(newText);
  if (from < 1) __throwError("#VALUE!", "REPLACE 的起始位置从 1 开始");
  if (n < 0) __throwError("#VALUE!", "REPLACE 的字符数不能为负");
  return text.slice(0, from - 1) + replacement + text.slice(from - 1 + n);
}

function SPLIT(s, sep) {
  const text = __text(s);
  const separator = __text(sep);
  if (separator === "") __throwError("#VALUE!", "SPLIT 的分隔符不能为空");
  const parts = text.split(separator);
  const out = new Values();
  for (let i = 0; i < parts.length; ++i) out.push(parts[i]);
  return out;
}

function __regex(pattern, flags, what) {
  try {
    return new RegExp(pattern, flags === undefined || flags === null ? "" : String(flags));
  } catch (e) {
    if (__isFatal(e)) throw e;
    __throwError("#VALUE!", (what || "REGEX") + " 的正则表达式无效");
  }
}

function REGEXMATCH(s, pattern, flags) {
  const text = __text(s);
  return __regex(__text(pattern), flags, "REGEXMATCH").test(text);
}

function REGEXEXTRACT(s, pattern, group) {
  const text = __text(s);
  const g = group === undefined || group === null ? 0 : __int(group, "REGEXEXTRACT");
  const hit = __regex(__text(pattern), undefined, "REGEXEXTRACT").exec(text);
  if (hit === null) return null;
  const value = g <= 0 ? hit[0] : hit[g];
  return value === undefined ? null : value;
}

// ---------------------------------------------------------------------------
// TEXT pattern formatting
// ---------------------------------------------------------------------------

const __DATE_TOKENS = ["SSS", "yyyy", "yy", "MM", "dd", "HH", "hh", "mm", "ss", "M", "d", "H", "h", "m", "s"];

// Walks a pattern, honouring "quoted literals", calling onToken for date
// tokens and onLiteral for every other piece.
function __scanPattern(pat, onToken, onLiteral) {
  let i = 0;
  while (i < pat.length) {
    const c = pat[i];
    if (c === '"') {
      const end = pat.indexOf('"', i + 1);
      if (end < 0) {
        onLiteral(pat.slice(i + 1));
        return;
      }
      onLiteral(pat.slice(i + 1, end));
      i = end + 1;
      continue;
    }
    let matched = false;
    for (let t = 0; t < __DATE_TOKENS.length; ++t) {
      const token = __DATE_TOKENS[t];
      if (pat.startsWith(token, i)) {
        onToken(token);
        i += token.length;
        matched = true;
        break;
      }
    }
    if (!matched) {
      onLiteral(c);
      ++i;
    }
  }
}

function __hasDateToken(pat) {
  let found = false;
  __scanPattern(pat, () => { found = true; }, () => {});
  return found;
}

function __formatDate(date, pat) {
  const hour = date.getHours();
  const hour12 = hour % 12 === 0 ? 12 : hour % 12;
  const map = {
    yyyy: () => __pad(date.getFullYear(), 4),
    yy: () => __pad(date.getFullYear() % 100, 2),
    MM: () => __pad(date.getMonth() + 1, 2),
    M: () => String(date.getMonth() + 1),
    dd: () => __pad(date.getDate(), 2),
    d: () => String(date.getDate()),
    HH: () => __pad(hour, 2),
    H: () => String(hour),
    hh: () => __pad(hour12, 2),
    h: () => String(hour12),
    mm: () => __pad(date.getMinutes(), 2),
    m: () => String(date.getMinutes()),
    ss: () => __pad(date.getSeconds(), 2),
    s: () => String(date.getSeconds()),
    SSS: () => __pad(date.getMilliseconds(), 3),
  };
  let out = "";
  __scanPattern(pat, (token) => { out += map[token](); }, (lit) => { out += lit; });
  return out;
}

function __groupDigits(digits) {
  let out = "";
  for (let i = 0; i < digits.length; ++i) {
    const fromEnd = digits.length - i;
    out += digits[i];
    if (fromEnd > 1 && (fromEnd - 1) % 3 === 0) out += ",";
  }
  return out;
}

// Mini Excel number pattern: 0 / # digits, , grouping, . decimals, % percent,
// literal currency or text elsewhere (¥, $, 元, quoted text, …).
function __formatNumber(value, pat) {
  let prefix = "";
  let suffix = "";
  let skeleton = "";
  let closed = false; // a digit/decimal spec was seen: later literals are suffix
  let percent = false;
  let grouping = false;
  let i = 0;
  while (i < pat.length) {
    const c = pat[i];
    if (c === '"') {
      const end = pat.indexOf('"', i + 1);
      const lit = end < 0 ? pat.slice(i + 1) : pat.slice(i + 1, end);
      i = end < 0 ? pat.length : end + 1;
      if (closed) suffix += lit;
      else prefix += lit;
      continue;
    }
    if (c === "%") {
      percent = true;
      if (closed) suffix += "%";
      else prefix += "%";
      ++i;
      continue;
    }
    if (c === ",") {
      if (closed) grouping = true;
      ++i;
      continue;
    }
    if (c === "0" || c === "#") {
      skeleton += c;
      closed = true;
      ++i;
      continue;
    }
    if (c === "." && skeleton.indexOf(".") < 0) {
      skeleton += ".";
      closed = true;
      ++i;
      continue;
    }
    if (closed) suffix += c;
    else prefix += c;
    ++i;
  }
  if (skeleton.length === 0) return prefix + suffix;

  const dot = skeleton.indexOf(".");
  const intSpec = dot >= 0 ? skeleton.slice(0, dot) : skeleton;
  const decSpec = dot >= 0 ? skeleton.slice(dot + 1) : "";
  const decimals = decSpec.length;
  let decMin = 0;
  for (let j = 0; j < decSpec.length; ++j) if (decSpec[j] === "0") ++decMin;
  let intMin = 0;
  for (let j = 0; j < intSpec.length; ++j) if (intSpec[j] === "0") ++intMin;

  const v = percent ? value * 100 : value;
  const negative = v < 0;
  const rounded = __roundHalfAway(Math.abs(v), decimals);
  const fixed = rounded.toFixed(decimals);
  const outDot = fixed.indexOf(".");
  let intDigits = outDot >= 0 ? fixed.slice(0, outDot) : fixed;
  let frac = outDot >= 0 ? fixed.slice(outDot + 1) : "";
  while (frac.length > decMin && frac.endsWith("0")) frac = frac.slice(0, -1);
  while (intDigits.length < intMin) intDigits = "0" + intDigits;
  if (intDigits === "0" && intMin === 0) intDigits = "";
  if (grouping && intDigits !== "") intDigits = __groupDigits(intDigits);
  const point = dot >= 0 && frac.length > 0 ? "." : "";
  return (negative && rounded !== 0 ? "-" : "") + prefix + intDigits + point + frac + suffix;
}

function TEXT(value, pattern) {
  const pat = pattern === undefined || pattern === null ? "" : __text(pattern);
  if (value instanceof Date) {
    if (Number.isNaN(value.getTime())) __throwError("#VALUE!", "TEXT 收到无效的日期");
    if (!__hasDateToken(pat)) __throwError("#VALUE!", "TEXT 的格式模式与日期值不匹配");
    return __formatDate(value, pat);
  }
  if (typeof value === "number") {
    if (Number.isNaN(value)) __throwError("#VALUE!", "TEXT 收到无效的数字");
    if (pat === "") return String(value);
    if (__hasDateToken(pat)) __throwError("#VALUE!", "TEXT 的格式模式与数字值不匹配");
    return __formatNumber(value, pat);
  }
  if (value === null || value === undefined) return "";
  return __text(value);
}

// ---------------------------------------------------------------------------
// Date & time
// ---------------------------------------------------------------------------

function NOW() {
  return new Date();
}

function TODAY() {
  const now = new Date();
  return new Date(now.getFullYear(), now.getMonth(), now.getDate());
}

function DATE(y, m, d) {
  const year = __int(y, "DATE");
  const month = m === undefined || m === null ? 1 : __int(m, "DATE");
  const day = d === undefined || d === null ? 1 : __int(d, "DATE");
  if (year < 0 || year > 9999) __throwError("#VALUE!", "DATE 的年份超出范围");
  const date = new Date(year, month - 1, day); // month/day roll over naturally
  // JavaScript maps years 0…99 to 1900+year; put the requested year back.
  if (year >= 0 && year <= 99) date.setFullYear(year);
  return date;
}

function YEAR(d) {
  return __toDate(d, "YEAR").getFullYear();
}

function MONTH(d) {
  return __toDate(d, "MONTH").getMonth() + 1;
}

function DAY(d) {
  return __toDate(d, "DAY").getDate();
}

function WEEKDAY(d, type) {
  const date = __toDate(d, "WEEKDAY");
  const kind = type === undefined || type === null ? 1 : __int(type, "WEEKDAY");
  const sundayFirst = date.getDay(); // 0 = Sunday … 6 = Saturday
  if (kind === 1) return sundayFirst + 1;
  if (kind === 2) return ((sundayFirst + 6) % 7) + 1;
  if (kind === 3) return (sundayFirst + 6) % 7;
  __throwError("#VALUE!", "WEEKDAY 不支持该日期类型");
}

function __dayDiff(a, b) {
  const da = Date.UTC(a.getFullYear(), a.getMonth(), a.getDate());
  const db = Date.UTC(b.getFullYear(), b.getMonth(), b.getDate());
  return Math.round((db - da) / 86400000);
}

function __daysInMonth(year, monthIndex) {
  return new Date(year, monthIndex + 1, 0).getDate();
}

// Whole months from a to b, counting a month-end start against a shorter
// month end the way Excel does (Jan 31 → Feb 28 is one full month).
function __fullMonths(a, b) {
  let months = (b.getFullYear() - a.getFullYear()) * 12 + (b.getMonth() - a.getMonth());
  const effStart = Math.min(a.getDate(), __daysInMonth(b.getFullYear(), b.getMonth()));
  if (b.getDate() < effStart) --months;
  return months;
}

function DATEDIF(start, end, unit) {
  const a = __toDate(start, "DATEDIF");
  const b = __toDate(end, "DATEDIF");
  const kind = __text(unit).toUpperCase();
  if (b.getTime() < a.getTime()) __throwError("#VALUE!", "DATEDIF 的结束日期早于开始日期");
  if (kind === "D") return __dayDiff(a, b);
  if (kind === "M") return __fullMonths(a, b);
  if (kind === "Y") return Math.floor(__fullMonths(a, b) / 12);
  if (kind === "YM") return ((__fullMonths(a, b) % 12) + 12) % 12;
  if (kind === "MD") {
    if (b.getDate() >= a.getDate()) return b.getDate() - a.getDate();
    return __daysInMonth(b.getFullYear(), b.getMonth() - 1) - a.getDate() + b.getDate();
  }
  if (kind === "YD") {
    let anchorYear = b.getFullYear();
    if (new Date(anchorYear, a.getMonth(), Math.min(a.getDate(), __daysInMonth(anchorYear, a.getMonth()))).getTime() > b.getTime()) {
      --anchorYear;
    }
    const anchor = new Date(anchorYear, a.getMonth(), Math.min(a.getDate(), __daysInMonth(anchorYear, a.getMonth())));
    return __dayDiff(anchor, b);
  }
  __throwError("#VALUE!", "DATEDIF 不支持该单位");
}

function __addMonths(d, n) {
  const total = d.getMonth() + n;
  const year = d.getFullYear() + Math.floor(total / 12);
  const month = ((total % 12) + 12) % 12;
  const day = Math.min(d.getDate(), __daysInMonth(year, month)); // month-end clamp
  return new Date(year, month, day, d.getHours(), d.getMinutes(), d.getSeconds(), d.getMilliseconds());
}

function __addDays(d, n) {
  const out = new Date(d.getTime());
  out.setDate(out.getDate() + n);
  return out;
}

function __addMs(d, n) {
  return new Date(d.getTime() + n);
}

function DATEADD(date, amount, unit) {
  const d = __toDate(date, "DATEADD");
  const n = Math.trunc(__num(amount, "DATEADD"));
  const kind = __text(unit).toLowerCase();
  if (kind === "y" || kind.startsWith("year")) return __addMonths(d, n * 12);
  if (kind === "m" || kind.startsWith("month")) return __addMonths(d, n);
  if (kind === "w" || kind.startsWith("week")) return __addDays(d, n * 7);
  if (kind === "d" || kind.startsWith("day")) return __addDays(d, n);
  if (kind === "h" || kind.startsWith("hour")) return __addMs(d, n * 3600000);
  if (kind === "min" || kind.startsWith("minute")) return __addMs(d, n * 60000);
  if (kind === "s" || kind === "sec" || kind.startsWith("second")) return __addMs(d, n * 1000);
  __throwError("#VALUE!", "DATEADD 不支持该单位");
}

// ---------------------------------------------------------------------------
// Financial
// ---------------------------------------------------------------------------

function PMT(rate, nper, pv, fv, type) {
  const r = __num(rate, "PMT");
  const n = __num(nper, "PMT");
  const v = __num(pv, "PMT");
  const f = fv === undefined || fv === null ? 0 : __num(fv, "PMT");
  const when = type === undefined || type === null ? 0 : __num(type, "PMT");
  if (n === 0) __throwError("#DIV/0!", "PMT 的期数不能为 0");
  if (r === 0) return __snap(-(v + f) / n);
  const pow = Math.pow(1 + r, n);
  return __result(__snap(-(v * pow + f) * (1 + r * when) / ((pow - 1) / r)), "PMT");
}

function FV(rate, nper, pmt, pv, type) {
  const r = __num(rate, "FV");
  const n = __num(nper, "FV");
  const p = __num(pmt, "FV");
  const v = pv === undefined || pv === null ? 0 : __num(pv, "FV");
  const when = type === undefined || type === null ? 0 : __num(type, "FV");
  if (r === 0) return __snap(-(v + p * n));
  const pow = Math.pow(1 + r, n);
  return __result(__snap(-(v * pow + p * (1 + r * when) * ((pow - 1) / r))), "FV");
}

function PV(rate, nper, pmt, fv, type) {
  const r = __num(rate, "PV");
  const n = __num(nper, "PV");
  const p = __num(pmt, "PV");
  const f = fv === undefined || fv === null ? 0 : __num(fv, "PV");
  const when = type === undefined || type === null ? 0 : __num(type, "PV");
  if (r === 0) return __snap(-(f + p * n));
  const pow = Math.pow(1 + r, n);
  return __result(__snap(-(f + p * (1 + r * when) * ((pow - 1) / r)) / pow), "PV");
}

function NPV(rate, ...values) {
  const r = __num(rate, "NPV");
  if (r === -1) __throwError("#DIV/0!", "NPV 的贴现率不能为 -1");
  let total = 0;
  let period = 1;
  for (const v of __flatten(values)) {
    if (v instanceof FormulaError) throw v;
    if (typeof v === "number" && !Number.isNaN(v)) {
      total += v / Math.pow(1 + r, period);
      ++period;
    }
  }
  return __snap(total);
}

function IRR(values, guess) {
  const flows = [];
  for (const v of __flatten([values])) {
    if (v instanceof FormulaError) throw v;
    if (typeof v === "number" && !Number.isNaN(v)) flows.push(v);
  }
  if (flows.length < 2) __throwError("#VALUE!", "IRR 至少需要两期现金流");
  let hasNegative = false;
  let hasPositive = false;
  for (let i = 0; i < flows.length; ++i) {
    if (flows[i] < 0) hasNegative = true;
    if (flows[i] > 0) hasPositive = true;
  }
  if (!hasNegative || !hasPositive) __throwError("#VALUE!", "IRR 需要同时含有正数和负数的现金流");
  const npvAt = (rate) => {
    let total = 0;
    for (let i = 0; i < flows.length; ++i) total += flows[i] / Math.pow(1 + rate, i);
    return total;
  };
  // Newton first, bisection as the fallback.
  let x = guess === undefined || guess === null ? 0.1 : __num(guess, "IRR");
  for (let step = 0; step < 100; ++step) {
    const f = npvAt(x);
    if (Number.isFinite(f) && Math.abs(f) < 1e-7) return __snap(x);
    let df = 0;
    for (let i = 1; i < flows.length; ++i) df += (-i * flows[i]) / Math.pow(1 + x, i + 1);
    if (!Number.isFinite(df) || df === 0) break;
    const next = x - f / df;
    if (!Number.isFinite(next)) break;
    if (Math.abs(next - x) < 1e-7) return __snap(next);
    x = next;
  }
  let lo = -0.9999;
  let hi = 10;
  let flo = npvAt(lo);
  let fhi = npvAt(hi);
  if (flo === 0) return lo;
  if (fhi === 0) return hi;
  if (flo * fhi > 0) __throwError("#VALUE!", "IRR 未找到解");
  for (let step = 0; step < 100; ++step) {
    const mid = (lo + hi) / 2;
    const fmid = npvAt(mid);
    if (Math.abs(fmid) < 1e-7 || hi - lo < 1e-7) return __snap(mid);
    if (flo * fmid < 0) {
      hi = mid;
      fhi = fmid;
    } else {
      lo = mid;
      flo = fmid;
    }
  }
  __throwError("#VALUE!", "IRR 未找到解");
}

// ---------------------------------------------------------------------------
// Aliases (must be the very same function objects)
// ---------------------------------------------------------------------------

var AVG = AVERAGE;
var POW = POWER;
var CEIL = CEILING;
