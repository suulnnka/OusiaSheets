// Tests for the built-in formula library (src/formula/builtins/builtins.js).
// Run from the repo root: node --test tests/formula/builtins.test.mjs
//
// The library defines globals when evaluated as a plain script, so these
// tests install a mock host on globalThis and evaluate it with
// vm.runInThisContext — exactly the way FormulaRuntime.cpp does.

import { test } from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { fileURLToPath } from "node:url";
import vm from "node:vm";

const sourcePath = fileURLToPath(new URL("../../src/formula/builtins/builtins.js", import.meta.url));
const source = readFileSync(sourcePath, "utf8");

// The C++ host embeds the file inside R"OUSIA_JS( … )OUSIA_JS".
assert.ok(!source.includes(')OUSIA_JS"'), "builtins.js must not contain the raw-string delimiter");
assert.ok(!/\bconsole\./.test(source), "builtins.js must not use console");
assert.ok(!/\bIntl\b/.test(source), "builtins.js must not use Intl");

// ---------------------------------------------------------------------------
// Mock host, installed before the library loads
// ---------------------------------------------------------------------------

const BEFORE = new Set(Object.getOwnPropertyNames(globalThis));
const matrices = new WeakMap();

function defineOwn(object, name, value) {
  Object.defineProperty(object, name, { value, writable: true, configurable: true, enumerable: true });
}

// A view built exactly the way the host builds one: RangeView.prototype,
// own rowCount/colCount, and never the constructor.
function makeView(matrix) {
  const v = Object.create(RangeView.prototype);
  defineOwn(v, "rowCount", matrix.length);
  defineOwn(v, "colCount", matrix.length > 0 ? matrix[0].length : 0);
  matrices.set(v, matrix);
  return v;
}

function missingView() {
  const v = Object.create(RangeView.prototype);
  defineOwn(v, "rowCount", 2);
  defineOwn(v, "colCount", 2);
  v.__missingTable = true;
  return v;
}

function shrunkView() {
  const v = Object.create(RangeView.prototype);
  defineOwn(v, "rowCount", 3);
  defineOwn(v, "colCount", 2);
  v.__shortTable = true;
  return v;
}

// A host-style FormulaError: prototype + own non-writable properties, the
// constructor never runs.
function err(code, message = "") {
  const e = Object.create(FormulaError.prototype);
  Object.defineProperty(e, "code", { value: code, enumerable: true });
  Object.defineProperty(e, "message", { value: message, enumerable: true });
  Object.defineProperty(e, "name", { value: "FormulaError", enumerable: true });
  return e;
}

function notFoundValue() {
  const e = err("#REF!", "未找到匹配值");
  Object.defineProperty(e, "notFound", { value: true, enumerable: true });
  return e;
}

globalThis.__rangeValues = (v) => {
  if (v && typeof v === "object" && v.__missingTable) throw err("#REF!", "引用的表格已不存在");
  if (v && typeof v === "object" && v.__shortTable) return [10, 20, 30, 40];
  if (matrices.has(v)) return matrices.get(v).flat();
  throw new TypeError("需要一个区域引用");
};
globalThis.__cellRow = () => 7;
globalThis.__cellCol = () => 3;

vm.runInThisContext(source, { filename: "builtins.js" });

// ---------------------------------------------------------------------------
// Helpers for the tests themselves
// ---------------------------------------------------------------------------

function assertCode(fn, code, extra) {
  assert.throws(fn, (e) => {
    if (!(e instanceof FormulaError)) return false;
    if (e.code !== code) return false;
    return extra === undefined || extra(e) === true;
  }, `expected a ${code} FormulaError`);
}

function closeTo(actual, expected, tolerance) {
  assert.ok(
    Math.abs(actual - expected) <= tolerance,
    `expected ${actual} to be within ${tolerance} of ${expected}`
  );
}

function relClose(actual, expected) {
  assert.ok(
    Math.abs(actual - expected) <= 1e-9 * Math.max(1, Math.abs(expected)),
    `expected ${actual} to equal ${expected}`
  );
}

// Independent loop-based references for the financial functions.
function refPMT(r, n, pv, fv = 0, type = 0) {
  if (r === 0) return -(pv + fv) / n;
  let growth = 0;
  for (let t = 1; t <= n; ++t) growth += Math.pow(1 + r, t - 1);
  return -(pv * Math.pow(1 + r, n) + fv) * (1 + r * type) / growth;
}
function refFV(r, n, pmt, pv = 0, type = 0) {
  if (r === 0) return -(pv + pmt * n);
  let paid = 0;
  for (let t = 1; t <= n; ++t) paid += pmt * Math.pow(1 + r, n - t);
  return -(pv * Math.pow(1 + r, n) + paid * (1 + r * type));
}
function refPV(r, n, pmt, fv = 0, type = 0) {
  if (r === 0) return -(fv + pmt * n);
  let discounted = 0;
  for (let t = 1; t <= n; ++t) discounted += pmt * Math.pow(1 + r, t - 1);
  return -(fv + discounted * (1 + r * type)) / Math.pow(1 + r, n);
}

// ---------------------------------------------------------------------------
// Global surface (autocomplete contract)
// ---------------------------------------------------------------------------

const PUBLIC_NAMES = [
  "ABS", "ALL", "AND", "AVERAGE", "AVG", "CEIL", "CEILING", "COALESCE", "COL", "COLS", "CONCAT", "COUNT", "COUNTA",
  "COUNTIF", "DATE", "DATEADD", "DATEDIF", "DAY", "FV", "FLOOR", "HLOOKUP", "IF", "IFERR", "IFERROR", "IFNA",
  "IFS", "INDEX", "IRR", "ISBLANK", "ISERR", "ISERROR", "ISNA", "ISNUMBER", "ISTEXT", "LEFT", "LEN", "LOWER", "MAX",
  "MATCH", "MEDIAN", "MID", "MIN", "MOD", "MONTH", "NOT", "NOW", "NPV", "OR", "POW", "POWER", "PMT", "PV",
  "RANDBETWEEN", "RAND", "REGEXEXTRACT", "REGEXMATCH", "REPLACE", "RIGHT", "ROUND", "ROWS", "ROW", "SQRT",
  "STDEV", "SUM", "SUMIF", "SUMIFS", "SPLIT", "SWITCH", "TEXT", "TEXTJOIN", "TODAY", "TRIM", "UPPER",
  "VLOOKUP", "WEEKDAY", "XLOOKUP", "YEAR",
  "RangeView", "FormulaError", "Values",
].sort();

test("every public built-in exists as an enumerable global without collisions", () => {
  for (const name of PUBLIC_NAMES) {
    assert.equal(typeof globalThis[name], "function", `${name} must be a function`);
    const descriptor = Object.getOwnPropertyDescriptor(globalThis, name);
    assert.ok(descriptor && descriptor.enumerable, `${name} must be an enumerable own property`);
    assert.ok(!BEFORE.has(name), `${name} must not shadow an existing global`);
  }
  const added = Object.getOwnPropertyNames(globalThis).filter((n) => !BEFORE.has(n));
  for (const name of added) {
    assert.ok(PUBLIC_NAMES.includes(name) || name.startsWith("__"), `unexpected new global: ${name}`);
  }
});

test("ALL() refuses everything but a whole column, which the transpiler handles", () => {
  assertCode(() => ALL(makeView([[1], [2]])), "#VALUE!");
  assertCode(() => ALL(1), "#VALUE!");
});

test("AVG/AVERAGE, POW/POWER and CEIL/CEILING are the same functions", () => {
  assert.equal(AVG, AVERAGE);
  assert.equal(POW, POWER);
  assert.equal(CEIL, CEILING);
});

test("host-style FormulaError values work with the class prototype", () => {
  const e = err("#REF!", "引用的表格已不存在");
  assert.ok(e instanceof FormulaError);
  assert.equal(e.code, "#REF!");
  assert.equal(e.message, "引用的表格已不存在");
  assert.equal(e.name, "FormulaError");
  assert.throws(() => { "use strict"; e.code = "#VALUE!"; }, TypeError);
  const mine = new FormulaError("#TYPE!", "类型错误");
  assert.equal(mine.code, "#TYPE!");
  assert.equal(mine.message, "类型错误");
  assert.equal(mine.name, "FormulaError");
  // Coercing an error propagates the error itself.
  const hostErr = err("#DIV/0!", "除以零");
  assert.throws(() => hostErr + 1, (x) => x === hostErr);
  assert.throws(() => String(hostErr), (x) => x === hostErr);
  assert.throws(() => `${hostErr}`, (x) => x === hostErr);
});

// ---------------------------------------------------------------------------
// RangeView
// ---------------------------------------------------------------------------

test("RangeView basics on host-style instances", () => {
  const v = makeView([[1, 2], [3, 4]]);
  assert.equal(v.rowCount, 2);
  assert.equal(v.colCount, 2);
  assert.equal(v.length, 4);
  assert.deepEqual([...v], [1, 2, 3, 4]);
  assert.deepEqual(v.rows, [[1, 2], [3, 4]]);
  assert.deepEqual(v.cols, [[1, 3], [2, 4]]);
  assert.deepEqual(v.toArray(), [1, 2, 3, 4]);
  assert.equal(v.cell(1, 1), 4);
  assert.equal(v.cell(0, 0), 1);
  assert.equal(v.cell(-1, 0), null, "negative coordinates are outside");
  assert.equal(v.cell(0, 5), null);
  assert.equal(v.cell(2, 0), null);
});

test("new RangeView() is an empty view", () => {
  const v = new RangeView();
  assert.equal(v.rowCount, 0);
  assert.equal(v.colCount, 0);
  assert.equal(v.length, 0);
  assert.deepEqual(v.toArray(), []);
  assert.equal(v.sum(), 0);
  assert.equal(v.first(), null);
  assert.equal(v.at(0), null);
  assert.deepEqual([...v], []);
  assert.throws(() => v.avg(), (e) => e.code === "#DIV/0!");
});

test("RangeView array-style methods", () => {
  const v = makeView([[1, 2], [3, 4]]);
  assert.deepEqual([...v.map((x) => x * 2)], [2, 4, 6, 8]);
  assert.deepEqual([...v.filter((x) => x % 2 === 0)], [2, 4]);
  assert.equal(v.reduce((a, b) => a + b, 0), 10);
  assert.equal(v.reduce((a, b) => a + b), 10);
  assert.equal(v.at(-1), 4);
  assert.equal(v.at(-4), 1);
  assert.equal(v.at(-5), null);
  assert.equal(v.at(99), null);
  assert.deepEqual([...v.slice(-2)], [3, 4]);
  assert.deepEqual([...v.slice(1, 3)], [2, 3]);
  assert.equal(v.find((x) => x > 2), 3);
  assert.equal(v.find((x) => false), null);
  assert.equal(v.findIndex((x) => x > 2), 2);
  assert.equal(v.findIndex((x) => false), -1);
  assert.equal(v.findLast((x) => x < 3), 2);
  assert.equal(v.some((x) => x > 3), true);
  assert.equal(v.some((x) => x > 4), false);
  assert.equal(v.every((x) => x > 0), true);
  let seen = 0;
  v.forEach(() => { ++seen; });
  assert.equal(seen, 4);
  assert.equal(v.includes(3), true);
  assert.equal(v.includes(9), false);
  assert.equal(v.indexOf(3), 2);
  assert.equal(v.indexOf(9), -1);
  assert.equal(v.join(" - "), "1 - 2 - 3 - 4");
  assert.equal(v.join(), "1,2,3,4");
  assert.equal(v.toString(), "1,2,3,4");
  assert.deepEqual([...v.keys()], [0, 1, 2, 3]);
  assert.deepEqual([...v.entries()], [[0, 1], [1, 2], [2, 3], [3, 4]]);
});

test("sort/reverse return new arrays and never mutate", () => {
  const v = makeView([[3, 1], [2, 4]]);
  assert.deepEqual([...v.sort()], [1, 2, 3, 4]);
  assert.deepEqual([...v.sort((a, b) => b - a)], [4, 3, 2, 1]);
  assert.deepEqual([...v.reverse()], [4, 2, 1, 3]);
  assert.deepEqual([...v.toArray()], [3, 1, 2, 4]);
});

test("concat always returns an array and handles views and scalars", () => {
  const v = makeView([[1, 2], [3, 4]]);
  const out = v.concat([5, 6], 7, makeView([[8]]));
  assert.ok(Array.isArray(out));
  assert.ok(out instanceof Values);
  assert.deepEqual([...out], [1, 2, 3, 4, 5, 6, 7, 8]);
  assert.deepEqual([...v.concat()], [1, 2, 3, 4]);
});

test("aggregation shortcuts", () => {
  const v = makeView([[2, "x"], [true, 6], [null, new Date(2026, 0, 1)], [4, 0]]);
  assert.deepEqual([...v.nums()], [2, 6, 4, 0]);
  assert.equal(v.sum(), 12);
  assert.equal(v.avg(), 3);
  assert.equal(v.count(), 4);
  assert.equal(v.countNums(), 4);
  assert.equal(v.countA(), 7);
  assert.equal(v.min(), 0);
  assert.equal(v.max(), 6);
  assert.equal(v.median(), 3);
  const odd = makeView([[5, 1], [3, 9]]);
  assert.equal(odd.median(), 4);
  const single = makeView([[7]]);
  assert.equal(single.median(), 7);
  const unique = makeView([[1, "1", 1, true, "1", null]]);
  assert.deepEqual([...unique.unique()], [1, "1", true, null]);
  const compact = makeView([[null, "", 0, false, 5]]);
  assert.deepEqual([...compact.compact()], [0, false, 5]);
  const blanks = makeView([[null, 5, 3]]);
  assert.equal(blanks.first(), 5);
  assert.equal(blanks.last(), 3);
  assert.equal(makeView([[null]]).first(), null);
  closeTo(STDEV(2, 4, 4, 4, 5, 5, 7, 9), 2.13809, 1e-4);
  closeTo(STDEV(2, 4, 4, 4, 5, 5, 7, 9), Math.sqrt(32 / 7), 1e-12);
  assertCode(() => STDEV(5), "#DIV/0!");
});

test("join formats dates, booleans and blanks like the spreadsheet", () => {
  const v = makeView([[new Date(2026, 0, 5, 15, 7, 9), true, null, 2.5]]);
  assert.equal(v.join("|"), "2026-01-05 15:07:09|TRUE||2.5");
});

test("the documented filter/avg chain works", () => {
  const v = makeView([[100, 2000], [3000, 50], [1500, 80]]);
  const filtered = v.filter((x) => x > 1000);
  assert.ok(Array.isArray(filtered));
  assert.ok(filtered instanceof Values);
  closeTo(filtered.avg(), 6500 / 3, 1e-9);
  const reduced = makeView([["x", 2], ["y", 3]]).filter((x) => typeof x === "number").reduce((a, x) => a + x, 0);
  assert.equal(reduced, 5);
});

test("__rangeValues is fetched once per view and cached", () => {
  const original = globalThis.__rangeValues;
  let calls = 0;
  globalThis.__rangeValues = (v) => { ++calls; return original(v); };
  try {
    const v = makeView([[1, 2], [3, 4]]);
    v.sum();
    v.sum();
    v.toArray();
    assert.equal(calls, 1);
  } finally {
    globalThis.__rangeValues = original;
  }
});

// ---------------------------------------------------------------------------
// Error propagation
// ---------------------------------------------------------------------------

test("a range holding an error makes consuming methods throw that error", () => {
  const boom = err("#DIV/0!", "除以零");
  const v = makeView([[1, boom], [3, 4]]);
  assert.throws(() => SUM(v), (e) => e === boom);
  assert.throws(() => [...v], (e) => e === boom);
  assert.throws(() => v.rows, (e) => e === boom);
  assert.throws(() => v.cols, (e) => e === boom);
  assert.throws(() => v.join(), (e) => e === boom);
  assert.throws(() => v.toString(), (e) => e === boom);
  assert.throws(() => v.toArray(), (e) => e === boom);
  assert.throws(() => v.sort(), (e) => e === boom);
  assert.throws(() => v.reverse(), (e) => e === boom);
  assert.throws(() => v.compact(), (e) => e === boom);
  assert.throws(() => v.nums(), (e) => e === boom);
  assert.throws(() => v.countA(), (e) => e === boom);
  assert.throws(() => COUNTA(v), (e) => e === boom);
  assert.throws(() => MIN(v), (e) => e === boom);
  assert.throws(() => CONCAT(v), (e) => e === boom);
});

test("callback methods pass error values through untouched", () => {
  const boom = err("#REF!", "引用失效");
  const v = makeView([[1, boom], [3, 4]]);
  const mapped = v.map((x) => x);
  assert.equal(mapped.length, 4);
  assert.equal(mapped[1], boom);
  assert.equal(v.filter(() => true)[1], boom);
  let received = null;
  v.forEach((x) => { if (received === null) received = x; });
  assert.equal(received, 1);
  assert.equal(v.reduce((a, x) => (a instanceof FormulaError ? a : x), boom), boom);
  // Coercing an error value throws the error itself.
  assert.throws(() => mapped[1] + 1, (e) => e === boom);
  assert.throws(() => `${mapped[1]}`, (e) => e === boom);
  // cell() and at() hand the raw value over.
  assert.equal(v.cell(0, 1), boom);
  assert.equal(v.at(1), boom);
});

test("a missing table throws #REF! and a shrunk table pads with blanks", () => {
  assertCode(() => SUM(missingView()), "#REF!");
  const v = shrunkView();
  assert.deepEqual(v.toArray(), [10, 20, 30, 40, null, null]);
  assert.deepEqual(v.rows, [[10, 20], [30, 40], [null, null]]);
  assert.equal(v.sum(), 100);
});

// ---------------------------------------------------------------------------
// Thunk helpers and the IFERROR family
// ---------------------------------------------------------------------------

function throwInternal() {
  const e = new Error("out of memory");
  e.name = "InternalError";
  throw e;
}

test("__iferror returns the fallback and re-throws InternalError", () => {
  assert.equal(__iferror(() => 1, () => 2), 1);
  assert.equal(__iferror(() => { throw new Error("x"); }, () => 2), 2);
  assert.throws(() => __iferror(throwInternal, () => 2), (e) => e.name === "InternalError");
});

test("__iserror catches anything catchable", () => {
  assert.equal(__iserror(() => 1), false);
  assert.equal(__iserror(() => { throw err("#REF!", "x"); }), true);
  assert.equal(__iserror(() => { throw new TypeError("x"); }), true);
  assert.throws(() => __iserror(throwInternal), (e) => e.name === "InternalError");
});

test("NA and ERR thunks differ exactly on notFound errors", () => {
  const nf = () => { throw __notFound(); };
  const div0 = () => { throw err("#DIV/0!", "除以零"); };
  assert.equal(__isna(nf), true);
  assert.equal(__ifna(nf, () => "fallback"), "fallback");
  assert.equal(__isna(() => 5), false);
  assertCode(() => __ifna(div0, () => "fallback"), "#DIV/0!");
  assert.throws(() => __isna(div0), (e) => e.code === "#DIV/0!");
  assert.throws(() => __isna(throwInternal), (e) => e.name === "InternalError");

  assert.equal(__iserr(nf), false);
  assertCode(() => __iferr(nf, () => "fallback"), "#REF!", (e) => e.notFound === true);
  assert.equal(__iferr(div0, () => "rescued"), "rescued");
  assert.equal(__iserr(div0), true);
  assert.equal(__iserr(() => 1), false);
  assert.equal(__iferr(() => { throw new TypeError("x"); }, () => "rescued"), "rescued");
  assert.throws(() => __iserr(throwInternal), (e) => e.name === "InternalError");
  assert.equal(__iserror(nf), true);
});

test("the direct IFERROR family handles values and functions", () => {
  const div0Val = err("#DIV/0!", "除以零");
  const nfVal = notFoundValue();
  assert.equal(IFERROR(div0Val, "fallback"), "fallback");
  assert.equal(IFERROR(5, "fallback"), 5);
  assert.equal(IFERROR(() => { throw new TypeError("t"); }, "fallback"), "fallback");
  assert.equal(IFERR(div0Val, "fallback"), "fallback");
  assert.equal(IFERR(nfVal, "fallback"), nfVal, "notFound passes through IFERR");
  assert.equal(ISERROR(div0Val), true);
  assert.equal(ISERROR(5), false);
  assert.equal(ISERR(div0Val), true);
  assert.equal(ISERR(nfVal), false);
  assert.equal(IFNA(nfVal, "fallback"), "fallback");
  assert.equal(IFNA(div0Val, "fallback"), div0Val);
  assert.equal(ISNA(nfVal), true);
  assert.equal(ISNA(div0Val), false);
});

test("lookup misses carry the notFound flag", () => {
  const grid = makeView([[10, "a"], [20, "b"]]);
  try {
    XLOOKUP(99, makeView([[10, 20]]), makeView([["a", "b"]]));
    assert.fail("expected a throw");
  } catch (e) {
    assert.ok(e instanceof FormulaError);
    assert.equal(e.code, "#REF!");
    assert.equal(e.message, "XLOOKUP 未找到匹配值");
    assert.equal(e.notFound, true);
  }
  assertCode(() => VLOOKUP(5, grid, 2), "#REF!", (e) => e.notFound === true);
});

// ---------------------------------------------------------------------------
// Flattening and aggregates
// ---------------------------------------------------------------------------

test("arguments flatten across scalars, arrays and views", () => {
  assert.equal(SUM(1, [2, [3, makeView([[4]])]], 5), 15);
  assert.equal(SUM(null, undefined, 2), 2);
  assert.equal(SUM(), 0);
  assert.equal(SUM("text", true, new Date(2026, 0, 1), [false]), 0);
  assert.equal(COUNT(1, "2", true, null, 3.5), 2);
  assert.equal(COUNTA(1, "2", true, null, "", 3.5), 5);
  assert.equal(MIN(), 0);
  assert.equal(MAX([]), 0);
  assert.equal(MIN(3, 1, 2), 1);
  assert.equal(MAX(3, 1, 2), 3);
  assert.equal(AVG(makeView([[2, 4], [6, 8]])), 5);
  assert.equal(AVERAGE(2, 4, 6), 4);
  assertCode(() => AVG(makeView([[]])), "#DIV/0!");
  assertCode(() => AVERAGE("a", "b"), "#DIV/0!");
  assertCode(() => MEDIAN(makeView([[]])), "#VALUE!");
  assert.equal(MEDIAN(5, 1, 3), 3);
  assert.equal(MEDIAN(5, 1, 3, 9), 4);
});

// ---------------------------------------------------------------------------
// Criteria
// ---------------------------------------------------------------------------

test("COUNTIF parses operators, wildcards and predicates", () => {
  assert.equal(COUNTIF(makeView([[60, 55, 70, 40]]), ">=60"), 2);
  assert.equal(COUNTIF(makeView([[60, 55, 70, 40]]), "<>55"), 3);
  assert.equal(COUNTIF(makeView([[60, 55, 70, 40]]), "<70"), 3);
  assert.equal(COUNTIF(makeView([["苹果", "香蕉", "苹果汁"]]), "苹果*"), 2);
  assert.equal(COUNTIF(makeView([["苹果", "香蕉", "苹果汁"]]), "苹果"), 1);
  assert.equal(COUNTIF(makeView([["3*4", "3x4", "34"]]), "3~*4"), 1);
  assert.equal(COUNTIF(makeView([[5, "5", 6, true]]), 5), 2);
  assert.equal(COUNTIF(makeView([[true, 1, false, "true"]]), true), 1);
  assert.equal(COUNTIF(makeView([[null, 0, ""]]), null), 1);
  assert.equal(COUNTIF(makeView([[1, 2, 3, 4]]), (v) => v > 2), 2);
});

test("SUMIF and SUMIFS", () => {
  assert.equal(SUMIF(makeView([[1, 2, 3, 4]]), ">=2"), 9);
  assert.equal(SUMIF(makeView([["a", "b", "a", "c"]]), "a", makeView([[10, 20, 30, 40]])), 40);
  assert.equal(
    SUMIFS(makeView([[10, 20, 30, 40]]), makeView([["a", "a", "b", "a"]]), "a", makeView([[1, 2, 3, 4]]), ">=2"),
    60
  );
  assertCode(() => SUMIFS(makeView([[10, 20, 30]]), makeView([["a", "b"]]), "a"), "#VALUE!");
  assertCode(() => SUMIFS(makeView([[10, 20, 30]]), makeView([["a", "b", "c"]]), "a", makeView([["x"]])), "#VALUE!");
});

// ---------------------------------------------------------------------------
// Rounding and arithmetic
// ---------------------------------------------------------------------------

test("ROUND is half away from zero and immune to binary noise", () => {
  assert.equal(ROUND(1.005, 2), 1.01);
  assert.equal(ROUND(2.675, 2), 2.68);
  assert.equal(ROUND(-2.5), -3);
  assert.equal(ROUND(2.5), 3);
  assert.equal(ROUND(1.234567, 2), 1.23);
  assert.equal(ROUND(1234.567, 2), 1234.57);
  assert.equal(ROUND(1250, -2), 1300);
  assert.equal(ROUND(1234.5, -2), 1200);
  assert.equal(ROUND(5), 5);
  assert.equal(ROUND(" 7 ", 1), 7);
});

test("FLOOR / CEILING step semantics", () => {
  assert.equal(FLOOR(2.5), 2);
  assert.equal(FLOOR(-2.5), -3);
  assert.equal(FLOOR(0.3, 0.1), 0.3);
  assert.equal(CEIL(2.5), 3);
  assert.equal(CEILING(-2.5), -2);
  assert.equal(CEILING(4.1, 2), 6);
  assert.equal(CEIL(0.3, 0.1), 0.3);
  assertCode(() => FLOOR(2, 0), "#DIV/0!");
  assertCode(() => CEILING(2, 0), "#DIV/0!");
});

test("MOD, ABS, POW, SQRT and error mapping", () => {
  assert.equal(MOD(-3, 2), 1);
  assert.equal(MOD(3, -2), -1);
  assert.equal(MOD(3, 2), 1);
  assert.ok(Math.abs(MOD(5.1, 0.1)) < 1e-12);
  assert.equal(ABS(null), 0);
  assert.equal(ABS(true), 1);
  assert.equal(ABS(-7), 7);
  assert.equal(ABS(" 7 "), 7);
  assert.equal(SQRT(9), 3);
  assert.equal(POW(2, 10), 1024);
  assertCode(() => MOD(1, 0), "#DIV/0!");
  assertCode(() => SQRT(-1), "#VALUE!");
  assertCode(() => POW(10, 400), "#DIV/0!");
  assertCode(() => ABS("abc"), "#VALUE!", (e) => e.message.includes("ABS"));
  assertCode(() => ROUND("abc"), "#VALUE!", (e) => e.message.includes("ROUND"));
  assert.equal(RAND() >= 0 && RAND() < 1, true);
  const roll = RANDBETWEEN(3, 3);
  assert.equal(roll, 3);
  for (let i = 0; i < 20; ++i) {
    const n = RANDBETWEEN(2, 5);
    assert.ok(n >= 2 && n <= 5 && Number.isInteger(n));
  }
});

// ---------------------------------------------------------------------------
// Logic
// ---------------------------------------------------------------------------

test("IF / IFS / SWITCH", () => {
  assert.equal(IF(true, 1, 2), 1);
  assert.equal(IF(0, 1, 2), 2);
  assert.equal(IF(3, 1, 2), 1);
  assert.equal(IF(null, 1), false);
  assert.equal(IF("x", 1, 2), 1);
  assert.equal(IF("", 1, 2), 2);
  assert.equal(IF(true, "对"), "对");
  assertCode(() => IF(true), "#VALUE!");

  assert.equal(IFS(false, "a", true, "b"), "b");
  assert.equal(IFS(true, "a"), "a");
  assert.equal(IFS(false, "a", "default"), "default");
  assertCode(() => IFS(false, "a", false, "b"), "#VALUE!");
  assertCode(() => IFS(true), "#VALUE!");

  assert.equal(SWITCH(2, 1, "一", 2, "二", "其他"), "二");
  assert.equal(SWITCH(9, 1, "一", "其他"), "其他");
  assert.equal(SWITCH("5", 5, "数字"), "数字");
  assert.equal(SWITCH(9, "默认"), "默认");
  assertCode(() => SWITCH(9, 1, "一"), "#VALUE!");
  assertCode(() => SWITCH(), "#VALUE!");
});

test("AND / OR require usable values and skip blanks", () => {
  assert.equal(AND(true, 1, "x"), true);
  assert.equal(AND(true, 0), false);
  assert.equal(AND(true, null), true);
  assert.equal(OR(false, null, false), false);
  assert.equal(OR(false, 3), true);
  assert.equal(OR(true), true);
  assertCode(() => AND(), "#VALUE!");
  assertCode(() => OR(null, null), "#VALUE!");
  assert.equal(NOT(true), false);
  assert.equal(NOT(0), true);
  assert.equal(NOT(null), true);
  assert.equal(NOT("x"), false);
  assert.equal(ISBLANK(null), true);
  assert.equal(ISBLANK(undefined), true);
  assert.equal(ISBLANK(0), false);
  assert.equal(ISBLANK(""), false);
  assert.equal(ISNUMBER(3.5), true);
  assert.equal(ISNUMBER("3.5"), false);
  assert.equal(ISNUMBER(err("#REF!", "x")), false, "type tests never throw on error values");
  assert.equal(ISTEXT("你好"), true);
  assert.equal(ISTEXT(5), false);
  const errVal = err("#JS_ERR!", "x");
  assert.equal(ISBLANK(errVal), false);
  assert.equal(COALESCE(null, undefined, 5), 5);
  assert.equal(COALESCE(null, "", 5), "", "empty text is not blank");
  assert.equal(COALESCE(null, makeView([[null, 7]]), 3), 7);
  assert.equal(COALESCE(makeView([[null, null]]), 1), 1);
  assert.equal(COALESCE(), null);
  assert.equal(COALESCE([], [[]]), null);
});

// ---------------------------------------------------------------------------
// Lookup
// ---------------------------------------------------------------------------

test("VLOOKUP exact, approximate, loose and blank results", () => {
  const grid = makeView([[10, "a"], [20, "b"], [30, "c"], [40, "d"]]);
  assert.equal(VLOOKUP(25, grid, 2), "b");
  assert.equal(VLOOKUP(100, grid, 2), "d");
  assertCode(() => VLOOKUP(5, grid, 2), "#REF!", (e) => e.notFound === true); // below every key
  assert.equal(VLOOKUP(30, grid, 2, true), "c");
  assert.equal(VLOOKUP("20", grid, 2, true), "b", "exact matches are loose");
  assert.equal(VLOOKUP(1, makeView([[1, null], [2, "x"]]), 2), null, "blank result cells are null");
  assertCode(() => VLOOKUP(5, grid, 2, true), "#REF!", (e) => e.notFound === true);
  assertCode(() => VLOOKUP(30, grid, 5, true), "#REF!", (e) => e.notFound === true);
});

test("HLOOKUP exact and approximate", () => {
  const grid = makeView([[10, 20, 30], ["a", "b", "c"]]);
  assert.equal(HLOOKUP(20, grid, 2), "b");
  assert.equal(HLOOKUP(21, grid, 2), "b");
  assert.equal(HLOOKUP(10, grid, 1, true), 10);
  assertCode(() => HLOOKUP(5, grid, 2, true), "#REF!", (e) => e.notFound === true);
  assertCode(() => HLOOKUP(20, grid, 9), "#REF!", (e) => e.notFound === true);
});

test("XLOOKUP match modes, search direction and fallbacks", () => {
  const keys = makeView([[10, 20, 30, 40]]);
  const returns = makeView([["甲", "乙", "丙", "丁"]]);
  assert.equal(XLOOKUP(30, keys, returns), "丙");
  assert.equal(XLOOKUP(35, keys, returns, undefined, -1), "丙", "next smaller");
  assert.equal(XLOOKUP(35, keys, returns, undefined, 1), "丁", "next larger");
  assert.equal(XLOOKUP(35, keys, returns, "缺省"), "缺省");
  assert.equal(XLOOKUP(35, keys, returns, () => 1 + 1), 2);
  const dupKeys = makeView([[10, 30, 30, 40]]);
  assert.equal(XLOOKUP(30, dupKeys, returns, undefined, 0, -1), "丙", "last→first search");
  const words = makeView([["apple", "banana", "apricot"]]);
  const fruitReturns = makeView([["甲", "乙", "丙"]]);
  assert.equal(XLOOKUP("ap*", words, fruitReturns, undefined, 2), "甲");
  assert.equal(XLOOKUP("ap*", words, fruitReturns, undefined, 2, -1), "丙");
  assertCode(() => XLOOKUP(99, keys, returns), "#REF!", (e) => e.notFound === true);
  assertCode(() => XLOOKUP(1, makeView([[1, 2]]), makeView([["a"]])), "#VALUE!");
});

test("MATCH and INDEX", () => {
  assert.equal(MATCH("b", makeView([["a", "b", "c"]])), 2);
  assert.equal(MATCH(2.5, makeView([[1, 2, 3, 4]]), -1), 2);
  assert.equal(MATCH(2.5, makeView([[1, 2, 3, 4]]), 1), 3);
  assert.equal(MATCH("c*", makeView([["cat", "dog", "cow"]]), 2), 1);
  assert.equal(MATCH(3, makeView([[1, 2], [3, 4]])), 3, "2-D ranges are searched row-major");
  assertCode(() => MATCH(99, makeView([[1, 2]])), "#REF!", (e) => e.notFound === true);

  const grid = makeView([[1, 2, 3], [4, 5, 6]]);
  assert.equal(INDEX(grid, 2, 3), 6);
  assert.equal(INDEX(grid, 5), 5, "a single index walks row-major");
  assert.equal(INDEX(grid, 1, 1), 1);
  assert.equal(INDEX([10, 20, 30], 2), 20);
  assertCode(() => INDEX(grid, 10), "#REF!", (e) => e.notFound === true);
  assertCode(() => INDEX(grid, 1, 9), "#REF!", (e) => e.notFound === true);
});

test("ROW / COL / ROWS / COLS", () => {
  assert.equal(ROW(), 7);
  assert.equal(COL(), 3);
  assertCode(() => ROW(makeView([[1]])), "#VALUE!");
  assertCode(() => COL(1), "#VALUE!");
  const grid = makeView([[1, 2], [3, 4], [5, 6]]);
  assert.equal(ROWS(grid), 3);
  assert.equal(COLS(grid), 2);
  assert.equal(ROWS([[1, 2], [3, 4]]), 2);
  assert.equal(COLS([[1, 2], [3, 4]]), 2);
  assert.equal(ROWS([1, 2, 3]), 3);
  assert.equal(COLS([1, 2, 3]), 1);
  assertCode(() => ROWS(5), "#VALUE!");
  assertCode(() => COLS("x"), "#VALUE!");
});

// ---------------------------------------------------------------------------
// Text
// ---------------------------------------------------------------------------

test("text functions", () => {
  assert.equal(CONCAT("a", 1, null, true), "a1TRUE");
  assert.equal(CONCAT("截止 ", new Date(2026, 1, 1, 8, 0, 0)), "截止 2026-02-01 08:00:00");
  assert.equal(CONCAT(), "");
  assert.equal(TEXTJOIN("-", true, ["a", "", null], makeView([["b", ""]]), "c"), "a-b-c");
  assert.equal(TEXTJOIN("-", false, ["a", "", null], "b"), "a---b");
  assert.equal(TEXTJOIN(",", true, []), "");
  assert.equal(LEFT("你好世界", 2), "你好");
  assert.equal(LEFT("abc"), "a");
  assert.equal(RIGHT("hello", 2), "lo");
  assert.equal(RIGHT("hello", 0), "");
  assert.equal(RIGHT("hi", 99), "hi");
  assert.equal(MID("hello", 2, 3), "ell");
  assert.equal(MID("hello", 10, 3), "");
  assertCode(() => MID("hello", 0, 1), "#VALUE!");
  assert.equal(LEN("你好"), 2);
  assert.equal(LEN(null), 0);
  assert.equal(TRIM("  a   b  "), "a b", "Excel trim collapses runs of spaces");
  assert.equal(UPPER("aBc"), "ABC");
  assert.equal(LOWER("aBc"), "abc");
  assert.equal(REPLACE("2026年", 1, 4, "2027"), "2027年");
  assert.equal(REPLACE("2026年", 5, 0, "度"), "2026度年", "inserting at position 5");
  assert.equal(REPLACE("abcdef", 2, 3, "XY"), "aXYef");
  const parts = SPLIT("a,b,c", ",");
  assert.ok(parts instanceof Values);
  assert.ok(Array.isArray(parts));
  assert.deepEqual([...parts], ["a", "b", "c"]);
  assertCode(() => SPLIT("a,b", ""), "#VALUE!");
});

test("REGEXMATCH and REGEXEXTRACT", () => {
  assert.equal(REGEXMATCH("Hello", "L+"), false);
  assert.equal(REGEXMATCH("Hello", "L+", "i"), true);
  assert.equal(REGEXMATCH("ORD-9", "\\d"), true);
  assertCode(() => REGEXMATCH("x", "("), "#VALUE!");
  assert.equal(REGEXEXTRACT("订单 ORD-123 完成", "ORD-\\d+"), "ORD-123");
  assert.equal(REGEXEXTRACT("订单 ORD-123 完成", "ORD-(\\d+)", 1), "123");
  assert.equal(REGEXEXTRACT("无", "ORD-(\\d+)"), null);
  assert.equal(REGEXEXTRACT("abc", "a(b)(c)", 5), null, "missing groups are null");
});

test("TEXT numeric patterns", () => {
  assert.equal(TEXT(1234.567, "0.00"), "1234.57");
  assert.equal(TEXT(1234.567, "#,##0.00"), "1,234.57");
  assert.equal(TEXT(0.128, "0.0%"), "12.8%");
  assert.equal(TEXT(0.25, "0%"), "25%");
  assert.equal(TEXT(5, "000"), "005");
  assert.equal(TEXT(0.5, "0.##"), "0.5");
  assert.equal(TEXT(1234.5, "¥#,##0"), "¥1,235");
  assert.equal(TEXT(1234.5, '"￥"#,##0'), "￥1,235");
  assert.equal(TEXT(12345678.9, "#,##0"), "12,345,679");
  assert.equal(TEXT(-1234.567, "0.00"), "-1234.57");
  assert.equal(TEXT(0, "0.00"), "0.00");
  assert.equal(TEXT(5), "5");
  assert.equal(TEXT("abc", "0.00"), "abc");
  assertCode(() => TEXT(5, "yyyy-MM-dd"), "#VALUE!");
  assertCode(() => TEXT(new Date(2026, 0, 1), "0.00"), "#VALUE!");
});

test("TEXT date patterns", () => {
  const d = new Date(2026, 0, 5, 15, 7, 9, 42);
  assert.equal(TEXT(d, "yyyy年M月d日"), "2026年1月5日");
  assert.equal(TEXT(d, "yyyy-MM-dd HH:mm:ss"), "2026-01-05 15:07:09");
  assert.equal(TEXT(d, "yy/MM/dd hh:mm:ss SSS"), "26/01/05 03:07:09 042");
  assert.equal(TEXT(new Date(2026, 5, 3), "M月d日"), "6月3日");
});

// ---------------------------------------------------------------------------
// Dates
// ---------------------------------------------------------------------------

test("NOW / TODAY / DATE / YEAR / MONTH / DAY", () => {
  assert.ok(NOW() instanceof Date);
  const today = TODAY();
  assert.equal(today.getHours() + today.getMinutes() + today.getSeconds() + today.getMilliseconds(), 0);
  assert.ok(+DATE(2026, 13, 1) === +new Date(2027, 0, 1), "months roll over");
  assert.ok(+DATE(2026, 1, 32) === +new Date(2026, 1, 1));
  assert.ok(+DATE(2026, 2, 30) === +new Date(2026, 2, 2));
  assert.equal(+DATE(2026, 5, 4), +new Date(2026, 4, 4));
  assert.equal(YEAR(DATE(2026, 5, 4)), 2026);
  assert.equal(MONTH(DATE(2026, 5, 4)), 5);
  assert.equal(DAY(DATE(2026, 5, 4)), 4);
  assert.equal(YEAR("2026-03-05T10:00:00"), 2026);
  assertCode(() => YEAR(null), "#VALUE!");
});

test("WEEKDAY types", () => {
  const saturday = DATE(2026, 12, 12);
  assert.equal(saturday.getDay(), 6, "2026-12-12 is a Saturday");
  assert.equal(WEEKDAY(saturday), 7);
  assert.equal(WEEKDAY(saturday, 1), 7);
  assert.equal(WEEKDAY(saturday, 2), 6);
  assert.equal(WEEKDAY(saturday, 3), 5);
  assertCode(() => WEEKDAY(saturday, 4), "#VALUE!");
});

test("DATEDIF units", () => {
  assert.equal(DATEDIF(DATE(2026, 1, 1), DATE(2026, 3, 1), "d"), 59);
  assert.equal(DATEDIF(DATE(2020, 6, 15), DATE(2026, 6, 14), "y"), 5);
  assert.equal(DATEDIF(DATE(2020, 6, 15), DATE(2026, 6, 15), "y"), 6);
  assert.equal(DATEDIF(DATE(2024, 1, 31), DATE(2024, 3, 1), "m"), 1);
  assert.equal(DATEDIF(DATE(2024, 1, 31), DATE(2024, 3, 2), "m"), 1, "Feb 29 + 1 month is Mar 2, still one month");
  assert.equal(DATEDIF(DATE(2026, 1, 30), DATE(2026, 3, 5), "md"), 3);
  assert.equal(DATEDIF(DATE(2024, 10, 15), DATE(2026, 2, 20), "ym"), 4);
  assert.equal(DATEDIF(DATE(2025, 3, 15), DATE(2026, 2, 10), "yd"), 332);
  assertCode(() => DATEDIF(DATE(2026, 1, 1), DATE(2025, 1, 1), "d"), "#VALUE!");
  assertCode(() => DATEDIF(DATE(2026, 1, 1), DATE(2026, 2, 1), "w"), "#VALUE!");
});

test("DATEADD units, clamping and time of day", () => {
  assert.ok(+DATEADD(DATE(2026, 1, 31), 1, "month") === +DATE(2026, 2, 28), "month-end clamp");
  assert.ok(+DATEADD(DATE(2026, 4, 30), -1, "m") === +DATE(2026, 3, 30));
  const keep = DATEADD(new Date(2026, 0, 31, 10, 30), 1, "M");
  assert.ok(+keep === +new Date(2026, 1, 28, 10, 30), "time of day is kept");
  assert.ok(+DATEADD(DATE(2026, 3, 15), -2, "months") === +DATE(2026, 1, 15));
  assert.ok(+DATEADD(DATE(2026, 12, 15), 3, "w") === +DATE(2027, 1, 5));
  assert.ok(+DATEADD(DATE(2026, 6, 1), 2, "DAY") === +DATE(2026, 6, 3));
  assert.ok(+DATEADD(DATE(2026, 6, 1), 2, "y") === +DATE(2028, 6, 1));
  const plus90 = DATEADD(DATE(2026, 1, 1), 90, "min");
  assert.equal(plus90.getHours(), 1);
  assert.equal(plus90.getMinutes(), 30);
  assert.ok(+DATEADD(DATE(2026, 1, 1), 500, "s") === new Date(2026, 0, 1).getTime() + 500000);
  assert.ok(+DATEADD(DATE(2026, 1, 1), 3, "h") === new Date(2026, 0, 1).getTime() + 10800000);
  assertCode(() => DATEADD(DATE(2026, 1, 1), 1, "fortnight"), "#VALUE!");
  assertCode(() => DATEADD("不是日期", 1, "d"), "#VALUE!");
});

// ---------------------------------------------------------------------------
// Financial
// ---------------------------------------------------------------------------

test("PMT / FV / PV against known values and independent simulations", () => {
  closeTo(PMT(0.05 / 12, 60, 10000), -188.712336, 0.001);
  closeTo(PMT(0.05 / 12, 60, 10000, 0, 1), -189.498638, 0.001);
  closeTo(FV(0.06 / 12, 10, -200, -500, 1), 2581.40, 0.01);
  closeTo(PV(0.08 / 12, 240, 500), -59777.15, 0.01);
  closeTo(PMT(0, 12, 1200), -100, 1e-9);
  closeTo(FV(0, 10, 100), -1000, 1e-9);
  closeTo(PV(0, 10, 50), -500, 1e-9);
  relClose(PMT(0.008, 10, 10000, 2000, 1), refPMT(0.008, 10, 10000, 2000, 1));
  relClose(PMT(0.05 / 12, 60, 10000), refPMT(0.05 / 12, 60, 10000));
  relClose(FV(0.005, 24, -300, -1000), refFV(0.005, 24, -300, -1000));
  relClose(FV(0.005, 24, -300, -1000, 1), refFV(0.005, 24, -300, -1000, 1));
  relClose(PV(0.0067, 36, 450, 5000), refPV(0.0067, 36, 450, 5000));
  relClose(PV(0.0067, 36, 450, 5000, 1), refPV(0.0067, 36, 450, 5000, 1));
  assertCode(() => PMT(0.1, 0, 1000), "#DIV/0!");
});

test("NPV discounts end-of-period cash flows", () => {
  closeTo(NPV(0.1, -10000, 3000, 4200, 6800), 1188.44, 0.01);
  closeTo(NPV(0.1, makeView([[-10000, 3000], [4200, 6800]])), 1188.44, 0.01);
  closeTo(NPV(0.1, -10000, 3000, null, 4200, 6800), 1188.44, 0.01, "blank cells are ignored");
  assertCode(() => NPV(-1, 1, 2), "#DIV/0!");
});

test("IRR solves by Newton with a bisection fallback", () => {
  closeTo(IRR(makeView([[-1000, 500, 500, 500]])), 0.23356, 0.0002);
  closeTo(IRR([-70000, 12000, 15000, 18000, 21000, 24000]), 0.080144, 0.00001);
  closeTo(IRR([-1000, 500, 500, 500], 0.9), 0.23356, 0.0002, "a far-off guess still converges");
  assertCode(() => IRR([1, 2, 3]), "#VALUE!", (e) => e.message.includes("正数和负数"));
  assertCode(() => IRR([-1, 1, -1]), "#VALUE!");
  assertCode(() => IRR([5]), "#VALUE!");
});

test("IFERROR family treats division by zero and NaN as errors", () => {
  // 1 / 0 and 0 / 0 do not throw in JavaScript; the thunks raise them as the
  // errors the host would store, so that IFERROR(A1 / A2, …) works on a
  // blank A2.
  assert.strictEqual(__iferror(() => 1 / 0, () => "fallback"), "fallback");
  assert.strictEqual(__iferror(() => 0 / 0, () => "fallback"), "fallback");
  assert.strictEqual(__iferr(() => -1 / 0, () => "fb"), "fb");
  assert.strictEqual(__iserror(() => 4 / null), true);
  assert.strictEqual(__iserr(() => 0 / 0), true);
  assert.strictEqual(IFERROR(1 / 0, "x"), "x");
  assert.strictEqual(ISERROR(NaN), true);
  // Finite results pass through untouched.
  assert.strictEqual(__iferror(() => 7, () => "fb"), 7);
  assert.strictEqual(__iserror(() => 7), false);
  // A plain non-finite result is not a lookup miss: the NA family leaves it.
  assert.strictEqual(__ifna(() => 1 / 0, () => "fb"), Infinity);
  assert.strictEqual(__isna(() => 1 / 0), false);
});
