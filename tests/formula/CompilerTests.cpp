#include <catch2/catch_all.hpp>

#include "FormulaFixture.h"
#include "formula/lexer/JsTokenizer.h"
#include "formula/transpiler/FormulaCompiler.h"

#include <string>
#include <vector>

using namespace ousia::core;
using namespace ousia::formula;

namespace {

std::string join(const std::vector<Token>& tokens)
{
    std::string out;
    for (const auto& token : tokens) {
        out += token.text;
        out += '|';
    }
    return out;
}

FormulaCompiler::Environment environmentFor(const DocumentModel& document, EntityId tableId)
{
    FormulaCompiler::Environment env;
    env.document = &document;
    env.where = Location{tableId, 0, 0};
    return env;
}

// Compiles *source* at A1 of the fixture table and returns the template.
std::string compileText(FormulaFixture& fixture, std::string_view source)
{
    const CompileResult result = FormulaCompiler::compile(source, environmentFor(fixture.model, fixture.tableId));
    INFO(result.error);
    REQUIRE(result.ok);
    return result.ir.text;
}

} // namespace

TEST_CASE("Tokenizer separates code from strings, templates and regex", "[formula][lexer]")
{
    std::vector<Token> tokens;
    std::string error;
    REQUIRE(JsTokenizer::tokenize("a + 'x' + `t ${b} ${ {c} } end` + /a\\/b/gi", tokens, &error));
    CHECK(join(tokens) == "a|+|'x'|+|t |${|b|}| |${|{|c|}|}| end`|+|/a\\/b/gi|");
    CHECK(tokens[4].type == TokenType::TemplateText);
    CHECK(tokens[5].is("${"));
    CHECK(tokens[8].type == TokenType::TemplateText);

    tokens.clear();
    REQUIRE(JsTokenizer::tokenize("x = a / b / c\nif (a) /re/.test(s)\ny /= 2", tokens, &error));
    CHECK(join(tokens) == "x|=|a|/|b|/|c|if|(|a|)|/re/|.|test|(|s|)|y|/=|2|");

    tokens.clear();
    REQUIRE(JsTokenizer::tokenize("// A1 B2\n/* C3 */ 0x1F 1_000 3.5e-2 42n 收入表", tokens, &error));
    CHECK(join(tokens) == "0x1F|1_000|3.5e-2|42n|收入表|");
    CHECK(tokens[0].type == TokenType::Number);
    CHECK(tokens[1].type == TokenType::Number);

    for (const char* bad : {"'unterminated", "\"a\nb\"", "/* never closed", "`open ${", "x = /bad["}) {
        tokens.clear();
        CHECK_FALSE(JsTokenizer::tokenize(bad, tokens, &error));
        CHECK_FALSE(error.empty());
    }
}

TEST_CASE("References are recognised only where JavaScript has an identifier", "[formula][compiler]")
{
    FormulaFixture fixture;
    const EntityId table = fixture.tableId;
    const auto compile = [&](std::string_view source) { return FormulaCompiler::compile(source, environmentFor(fixture.model, table)); };

    SECTION("plain references")
    {
        CHECK(compileText(fixture, "A1 + B1 * 0.13") == "__C(0) + __C(1) * 0.13");
        CHECK(compileText(fixture, "SUM(B2:B20)") == "SUM(__R(0))");
        CHECK(compileText(fixture, "IF(C2 >= 60, \"及格\", \"不及格\")") == "IF(__C(0) >= 60, \"及格\", \"不及格\")");
        CHECK(compileText(fixture, "a1 + b2") == "__C(0) + __C(1)"); // lowercase, undeclared
        CHECK(compileText(fixture, "$A$1 + A$2 + $B3") == "__C(0) + __C(1) + __C(2)");
        const CompileResult r = compile("A1 + B1 * 0.13");
        REQUIRE(r.ok);
        REQUIRE(r.ir.refs.size() == 2);
        CHECK(r.ir.refs[0].kind == RefSlot::Kind::Cell);
        CHECK(r.ir.refs[0].startRowId == fixture.table->rowIdAt(0));
        CHECK(r.ir.refs[0].startColId == fixture.table->colIdAt(0));
        CHECK(r.ir.refs[1].startColId == fixture.table->colIdAt(1));
        CHECK_FALSE(r.ir.blockMode);
        CHECK_FALSE(r.ir.usesVolatile);

        const CompileResult locked = compile("$A$1 + $B2");
        REQUIRE(locked.ok);
        CHECK(locked.ir.refs[0].lockStartRow);
        CHECK(locked.ir.refs[0].lockStartCol);
        CHECK(locked.ir.refs[1].lockStartCol);
        CHECK_FALSE(locked.ir.refs[1].lockStartRow);
    }

    SECTION("never inside literals, comments, property names or keys")
    {
        CHECK(compileText(fixture, "'A1' + \"B2:B5\"") == "'A1' + \"B2:B5\"");
        CHECK(compileText(fixture, "`总计: ${SUM(A1:A5)}元`") == "`总计: ${SUM(__R(0))}元`");
        CHECK(compileText(fixture, "// A1\nB2 /* C3 */") == "// A1\n__C(0) /* C3 */");
        CHECK(compileText(fixture, "text.match(/ORD-(\\d+)/)") == "text.match(/ORD-(\\d+)/)");
        CHECK(compileText(fixture, "data.B2 + obj?.A1") == "data.B2 + obj?.A1");
        CHECK(compileText(fixture, "({ A1: 100, v: B2 })") == "({ A1: 100, v: __C(0) })");
        CHECK(compileText(fixture, "({ A1, B2 })") == "({ A1, B2 })"); // shorthand
        CHECK(compileText(fixture, "A2?.match(/x/)?.[1] ?? \"无订单号\"") == "__C(0)?.match(/x/)?.[1] ?? \"无订单号\"");
    }

    SECTION("never where a local name shadows the coordinate")
    {
        CHECK(compileText(fixture, "{ const A1 = 10; return A1 * 2; }") == "{ const A1 = 10; return A1 * 2; }");
        CHECK(compileText(fixture, "(a1) => a1 * 2") == "(a1) => a1 * 2");
        CHECK(compileText(fixture, "A1 => A1 + B2") == "A1 => A1 + __C(0)");
        CHECK(compileText(fixture, "x => x + a1") == "x => x + __C(0)");
        CHECK(// A default value is evaluated, so A3 there is a reference; only the bound names are locals.
        compileText(fixture, "const { a1, b: c2 = A3 } = obj; A1") == "const { a1, b: c2 = __C(0) } = obj; __C(1)");
        CHECK(compileText(fixture, "const [a1, [b2]] = arr; c3") == "const [a1, [b2]] = arr; __C(0)");
        CHECK(compileText(fixture, "function f(A1, { b2 }) { return A1 + b2; } C3") == "function f(A1, { b2 }) { return A1 + b2; } __C(0)");
        CHECK(compileText(fixture, "try { x } catch (e1) { e1 } A1") == "try { x } catch (e1) { e1 } __C(0)");
        CHECK(compileText(fixture, "for (const a1 of list) { a1 } B1") == "for (const a1 of list) { a1 } __C(0)");
        CHECK(compileText(fixture, "for (a1 of list) { a1 } B1") == "for (a1 of list) { a1 } __C(0)");
        CHECK(compileText(fixture, "class A1 { m(B2) { return B2; } } C3") == "class A1 { m(B2) { return B2; } } __C(0)");
    }

    SECTION("colons that are not range separators")
    {
        // A conditional's colon, and a range inside its true branch.
        CHECK(compileText(fixture, "x ? A1 : B2") == "x ? __C(0) : __C(1)");
        CHECK(compileText(fixture, "x ? A1:B2 : C3") == "x ? __R(0) : __C(1)");
        CHECK(compileText(fixture, "x ? A1 : B2, y") == "x ? __C(0) : __C(1), y");
        // Nested conditionals: the first colon closes the inner question.
        CHECK(compileText(fixture, "a ? b ? x1 : y2 : z") == "a ? b ? __C(0) : __C(1) : z");
        // Labels, switch cases and object keys.
        CHECK(compileText(fixture, "{ loop1: for (;;) { break loop1; } }") == "{ loop1: for (;;) { break loop1; } }");
        CHECK(compileText(fixture, "{ A1: for (;;) { break A1; } }") == "{ A1: for (;;) { break A1; } }");
        CHECK(compileText(fixture, "switch (x) { case A1: return B2; case 3: return 4; default: return C1; }")
            == "switch (x) { case __C(0): return __C(1); case 3: return 4; default: return __C(2); }");
        CHECK(compileText(fixture, "({ 2: 3, a: x ? 1 : 2 })") == "({ 2: 3, a: x ? 1 : 2 })");
        CHECK(compileText(fixture, "({ a: x ? { b: A1 } : { b: B2 } })") == "({ a: x ? { b: __C(0) } : { b: __C(1) } })");
        // Row and column ranges where nothing else claims the colon.
        CHECK(compileText(fixture, "SUM(B:B)") == "SUM(__R(0))");
        CHECK(compileText(fixture, "SUM(B:D) + SUM(2:4)") == "SUM(__R(0)) + SUM(__R(1))");
        CHECK(compileText(fixture, "ALL(B:B)") == "__R(0)");
    }

    SECTION("statement blocks")
    {
        const CompileResult block = compile("{\n  const rows = A2:C50.rows;\n  return rows.length + B1;\n}");
        REQUIRE(block.ok);
        CHECK(block.ir.blockMode);
        CHECK(block.ir.text == "{\n  const rows = __R(0).rows;\n  return rows.length + __C(1);\n}");
        const CompileResult statements = compile("const a = A1; return a * 2;");
        REQUIRE(statements.ok);
        CHECK(statements.ir.blockMode);
        CHECK(statements.ir.text == "const a = __C(0); return a * 2;");
    }

    SECTION("volatile functions and reserved names are noticed")
    {
        CompileResult result = compile("RAND() + A1 + NOW()");
        REQUIRE(result.ok);
        CHECK(result.ir.usesVolatile);
        result = compile("NOW + A1"); // not a call
        REQUIRE(result.ok);
        CHECK_FALSE(result.ir.usesVolatile);
        CHECK(result.ir.text == "NOW + __C(0)");
        CHECK_FALSE(compile("__C(0)").ok);
        CHECK_FALSE(compile("A1 + __T1").ok);
        CHECK_FALSE(compile("   ").ok);
        CHECK_FALSE(compile("'unterminated").ok);
    }

    SECTION("coordinates outside the table stay compilable and become dangling")
    {
        const CompileResult result = compile("Z99 + A1");
        REQUIRE(result.ok);
        CHECK(result.ir.refs[0].startRowId == kInvalidId);
        CHECK(result.ir.refs[0].startColId == kInvalidId);
        CHECK(result.ir.refs[1].startRowId != kInvalidId);
    }
}

TEST_CASE("Qualified, title and whole-column references", "[formula][compiler]")
{
    FormulaFixture fixture;
    const EntityId sheet = fixture.sheetId;
    Table& income = fixture.model.addTable(sheet, "收入表", 500.0, 0.0, 8, 3);
    income.options.headerRows = 1;
    fixture.model.cellAtPos(income.id(), 0, 0).value = CellValue::text("一月");
    fixture.model.cellAtPos(income.id(), 0, 1).value = CellValue::text("二月");
    Table& budget = fixture.model.addTable(sheet, "2026 预算", 500.0, 400.0, 4, 2);
    Sheet& second = fixture.model.addSheet("明细页");
    Table& detail = fixture.model.addTable(second.id, "收入表", 0.0, 0.0, 5, 2);

    const auto compileIn = [&](EntityId tableId, std::string_view source) {
        FormulaCompiler::Environment env;
        env.document = &fixture.model;
        env.where = Location{tableId, 0, 0};
        return FormulaCompiler::compile(source, env);
    };
    const auto at = [&](EntityId tableId, std::string_view source) {
        const CompileResult result = compileIn(tableId, source);
        INFO(result.error);
        REQUIRE(result.ok);
        return result.ir;
    };

    SECTION("table names")
    {
        const FormulaIr ir = at(fixture.tableId, "收入表::B2:B20.filter(x => x > 100).avg()");
        CHECK(ir.text == "__R(0).filter(x => x > 100).avg()");
        REQUIRE(ir.refs.size() == 1);
        CHECK(ir.refs[0].tableId == income.id());
        CHECK(ir.refs[0].explicitTable);
        CHECK(ir.refs[0].kind == RefSlot::Kind::Range);
        CHECK(fixture.engine->shifted(ir, Location{fixture.tableId, 0, 0}, Location{fixture.tableId, 2, 0}).refs[0].tableId == income.id());

        const FormulaIr quoted = at(fixture.tableId, "'2026 预算'::B2 * 1.05");
        REQUIRE(quoted.refs.size() == 1);
        CHECK(quoted.refs[0].tableId == budget.id());
        CHECK(FormulaCompiler::renderSource(fixture.model, quoted, Location{fixture.tableId, 0, 0}) == "'2026 预算'::B2 * 1.05");

        // Across sheets the full path is needed; the short name stays ambiguous.
        const FormulaIr cross = at(fixture.tableId, "明细页::收入表::B2");
        REQUIRE(cross.refs.size() == 1);
        CHECK(cross.refs[0].tableId == detail.id());
        const FormulaIr ambiguous = at(fixture.tableId, "收入表::B2");
        CHECK(ambiguous.refs[0].tableId == income.id()); // the same sheet wins
    }

    SECTION("titles")
    {
        const FormulaIr title = at(income.id(), "@[一月] * 2");
        REQUIRE(title.refs.size() == 1);
        CHECK(title.refs[0].kind == RefSlot::Kind::TitleCell);
        CHECK(title.refs[0].title == "一月");
        CHECK(title.refs[0].tableId == income.id());
        // The column is looked up by its header, the row is the formula's own.
        const auto titleBounds = FormulaCompiler::resolveReference(fixture.model, title.refs[0], Location{income.id(), 2, 2});
        REQUIRE(titleBounds.has_value());
        CHECK(titleBounds->col1 == 0);
        CHECK(titleBounds->row1 == 2);
        CHECK(titleBounds->isSingleCell());
        CHECK(FormulaCompiler::renderSource(fixture.model, title, Location{income.id(), 2, 2}) == "@[一月] * 2");

        const FormulaIr column = at(fixture.tableId, "收入表::[二月].sum()");
        REQUIRE(column.refs.size() == 1);
        CHECK(column.refs[0].kind == RefSlot::Kind::TitleRange);
        const auto columnBounds = FormulaCompiler::resolveReference(fixture.model, column.refs[0], Location{fixture.tableId, 0, 0});
        REQUIRE(columnBounds.has_value());
        CHECK(columnBounds->col1 == 1);
        CHECK(columnBounds->col2 == 1);
        CHECK(columnBounds->row1 == 1);
        CHECK(columnBounds->row2 == 7);

        const auto missing = compileIn(income.id(), "@[不存在]");
        REQUIRE(missing.ok);
        CHECK_FALSE(FormulaCompiler::resolveReference(fixture.model, missing.ir.refs[0], Location{income.id(), 2, 0}).has_value());
    }

    SECTION("whole columns cover the body only, ALL also the bands")
    {
        const FormulaIr body = at(income.id(), "B:B.sum()");
        const auto bodyBounds = FormulaCompiler::resolveReference(fixture.model, body.refs[0], Location{income.id(), 0, 0});
        REQUIRE(bodyBounds.has_value());
        CHECK(bodyBounds->row1 == 1);
        CHECK(bodyBounds->row2 == 7);
        CHECK(bodyBounds->col1 == 1);
        CHECK(bodyBounds->col2 == 1);

        const FormulaIr all = at(income.id(), "ALL(B:B).sum()");
        CHECK(all.refs[0].includeBands);
        const auto allBounds = FormulaCompiler::resolveReference(fixture.model, all.refs[0], Location{income.id(), 0, 0});
        REQUIRE(allBounds.has_value());
        CHECK(allBounds->row1 == 0);
        CHECK(allBounds->row2 == 7);

        const FormulaIr rows = at(fixture.tableId, "2:4");
        const auto rowBounds = FormulaCompiler::resolveReference(fixture.model, rows.refs[0], Location{fixture.tableId, 0, 0});
        REQUIRE(rowBounds.has_value());
        CHECK(rowBounds->row1 == 1);
        CHECK(rowBounds->row2 == 3);
        CHECK(rowBounds->col2 == 5);
        CHECK(FormulaCompiler::renderSource(fixture.model, rows, Location{fixture.tableId, 0, 0}) == "2:4");
    }
}

TEST_CASE("Reference text is built for the formula editor", "[formula][compiler]")
{
    FormulaFixture fixture;
    Table& income = fixture.model.addTable(fixture.sheetId, "收入", 0.0, 300.0, 8, 3);
    Table& budget = fixture.model.addTable(fixture.sheetId, "2026 预算", 0.0, 600.0, 4, 2);
    const Location here{fixture.tableId, 0, 0};

    using Compiler = FormulaCompiler;
    using Rect = Compiler::CellRect;
    using Locks = Compiler::ReferenceLocks;
    CHECK(Compiler::referenceText(fixture.model, here, fixture.tableId, Rect{1, 1, 1, 1}) == "B2");
    CHECK(Compiler::referenceText(fixture.model, here, fixture.tableId, Rect{1, 1, 3, 2}) == "B2:C4");
    CHECK(Compiler::referenceText(fixture.model, here, fixture.tableId, Rect{0, 1, 0, 2, false, true}) == "B:C");
    CHECK(Compiler::referenceText(fixture.model, here, fixture.tableId, Rect{1, 0, 2, 0, true, false}) == "2:3");
    CHECK(Compiler::referenceText(fixture.model, here, fixture.tableId, Rect{1, 1, 3, 2}, Locks{true, false, false, true}) == "B$2:$C4");
    CHECK(Compiler::referenceText(fixture.model, here, income.id(), Rect{0, 0, 0, 0}) == "收入::A1");
    CHECK(Compiler::referenceText(fixture.model, here, income.id(), Rect{0, 0, 2, 1}, {}, true) == "收入::A1:B3");
    CHECK(Compiler::referenceText(fixture.model, here, fixture.tableId, Rect{0, 0, 0, 0}, {}, true) == "数据::A1");
    CHECK(Compiler::referenceText(fixture.model, here, budget.id(), Rect{0, 0, 0, 0}) == "'2026 预算'::A1");
    // A sheet qualifier when the table lives on another sheet.
    Sheet& other = fixture.model.addSheet("明细页");
    Table& detail = fixture.model.addTable(other.id, "收入", 0.0, 0.0, 4, 2);
    CHECK(Compiler::referenceText(fixture.model, here, detail.id(), Rect{0, 0, 0, 0}) == "明细页::收入::A1");
    // Outside the table: nothing to insert.
    CHECK(Compiler::referenceText(fixture.model, here, income.id(), Rect{0, 0, 9, 0}).empty());
    CHECK(Compiler::referenceText(fixture.model, here, kInvalidId, Rect{0, 0, 0, 0}).empty());

    // What it builds is what the compiler reads back.
    const std::string text = Compiler::referenceText(fixture.model, here, income.id(), Rect{1, 1, 4, 2}) + ".sum() * "
        + Compiler::referenceText(fixture.model, here, budget.id(), Rect{2, 1, 2, 1}, Locks{true, true, true, true});
    const CompileResult compiled = FormulaCompiler::compile(text, environmentFor(fixture.model, fixture.tableId));
    INFO(text);
    INFO(compiled.error);
    REQUIRE(compiled.ok);
    CHECK(text == "收入::B2:C5.sum() * '2026 预算'::$B$3");
    CHECK(FormulaCompiler::renderSource(fixture.model, compiled.ir, here) == text);
    REQUIRE(compiled.ir.refs.size() == 2);
    CHECK(compiled.ir.refs[1].lockStartRow);
}

TEST_CASE("IFERROR arguments become thunks and render back", "[formula][compiler]")
{
    FormulaFixture fixture;
    const auto env = environmentFor(fixture.model, fixture.tableId);
    const CompileResult result = FormulaCompiler::compile("IFERROR (A1 / B1, \"x\") + ISERROR(C1)", env);
    INFO(result.error);
    REQUIRE(result.ok);
    CHECK(result.ir.text == "IFERROR__T1 (__C(0) / __C(1)__T2, \"x\"__T3) + ISERROR__T1(__C(2)__T3)");
    CHECK(FormulaCompiler::executable(result.ir) == "__iferror(() => (__C(0) / __C(1)), () => ( \"x\")) + __iserror(() =>(__C(2)))");
    const std::string rendered = FormulaCompiler::renderSource(fixture.model, result.ir, env.where);
    CHECK(rendered == "IFERROR (A1 / B1, \"x\") + ISERROR(C1)");

    // Nested calls keep their own argument lists.
    const CompileResult nested = FormulaCompiler::compile("IFERROR(IFNA(A1, 0), f(B1, 2))", env);
    REQUIRE(nested.ok);
    CHECK(FormulaCompiler::executable(nested.ir) == "__iferror(() =>(__ifna(() =>(__C(0)), () => ( 0))), () => ( f(__C(1), 2)))");
    CHECK(FormulaCompiler::renderSource(fixture.model, nested.ir, env.where) == "IFERROR(IFNA(A1, 0), f(B1, 2))");

    // Commas inside parentheses, including arrow parameters, belong to the
    // argument and do not split the thunk.
    const CompileResult nestedCommas = FormulaCompiler::compile("IFERROR(f(A1, B1) * ((a, b) => a)(C1, 2), \"x\")", env);
    REQUIRE(nestedCommas.ok);
    CHECK(FormulaCompiler::executable(nestedCommas.ir)
        == "__iferror(() =>(f(__C(0), __C(1)) * ((a, b) => a)(__C(2), 2)), () => ( \"x\"))");
    CHECK(FormulaCompiler::renderSource(fixture.model, nestedCommas.ir, env.where) == "IFERROR(f(A1, B1) * ((a, b) => a)(C1, 2), \"x\")");

    // A user variable named IFERROR is an ordinary identifier.
    const CompileResult shadowed = FormulaCompiler::compile("const IFERROR = f; IFERROR(A1, 2)", env);
    REQUIRE(shadowed.ok);
    CHECK(shadowed.ir.text == "const IFERROR = f; IFERROR(__C(0), 2)");
}

TEST_CASE("IR round-trips through JSON and exposes pill positions", "[formula][compiler]")
{
    FormulaFixture fixture;
    const auto env = environmentFor(fixture.model, fixture.tableId);
    const CompileResult result = FormulaCompiler::compile("B2:B10.filter(x => x > 预算::$C$1).sum() * 1.05", env);
    INFO(result.error);
    REQUIRE(result.ok);
    const Json json = result.ir.toJson();
    CHECK(json["version"].toInt() == 1);
    CHECK(json["mode"].toString() == "expr");
    CHECK(json["refs"].size() == 2);
    CHECK(json["refs"][0]["kind"].toString() == "range");
    CHECK(json["refs"][0]["explicit_table"].toBool() == false);
    CHECK(json["refs"][1]["kind"].toString() == "cell");
    CHECK(json["refs"][1]["explicit_table"].toBool() == true);
    CHECK(json["refs"][1]["lock_row"].toBool() == true);
    CHECK(json["refs"][1]["lock_col"].toBool() == true);

    const auto back = FormulaIr::parse(result.ir.serialize());
    REQUIRE(back.has_value());
    CHECK(back->toJson() == json);
    CHECK_FALSE(FormulaIr::parse("{\"version\":99}").has_value());
    CHECK_FALSE(FormulaIr::parse("not json").has_value());

    std::string rendered;
    const auto pills = FormulaCompiler::pillSpans(fixture.model, result.ir, env.where, &rendered);
    REQUIRE(pills.size() == 2);
    CHECK(pills[0].slot == 0);
    CHECK(pills[1].slot == 1);
    CHECK(rendered.substr(pills[0].start, pills[0].length) == "B2:B10");
    CHECK(rendered.substr(pills[1].start, pills[1].length) == "#REF!"); // no table is called 预算 here
    CHECK(rendered == "B2:B10.filter(x => x > #REF!).sum() * 1.05");
}

TEST_CASE("Autofill shifts unlocked references and keeps locked ones", "[formula][compiler]")
{
    FormulaFixture fixture;
    const auto env = environmentFor(fixture.model, fixture.tableId);
    const CompileResult result = FormulaCompiler::compile("$A$1 + A$2 + $B3 + C4 + B2:C5 + SUM(D:D)", env);
    INFO(result.error);
    REQUIRE(result.ok);
    REQUIRE(result.ir.refs.size() == 6);

    const Location from{fixture.tableId, 0, 0};
    const FormulaIr moved = FormulaCompiler::shifted(fixture.model, result.ir, from, Location{fixture.tableId, 2, 1});
    const std::string text = FormulaCompiler::renderSource(fixture.model, moved, Location{fixture.tableId, 2, 1});
    CHECK(text == "$A$1 + B$2 + $B5 + D6 + C4:D7 + SUM(E:E)");

    // Far up and left: everything unlocked leaves the table.
    const FormulaIr out = FormulaCompiler::shifted(fixture.model, result.ir, from, Location{fixture.tableId, -5, -5});
    const std::string dangling = FormulaCompiler::renderSource(fixture.model, out, Location{fixture.tableId, 0, 0});
    CHECK(dangling == "$A$1 + #REF! + #REF! + #REF! + #REF! + SUM(#REF!)");

    // Copying into another table re-targets relative references.
    Table& other = fixture.model.addTable(fixture.sheetId, "其它", 0.0, 600.0, 10, 6);
    const FormulaIr copied = FormulaCompiler::shifted(fixture.model, result.ir, from, Location{other.id(), 0, 0});
    CHECK(copied.refs[3].tableId == other.id());
    CHECK(copied.refs[3].startRowId == other.rowIdAt(3));
    CHECK(copied.refs[4].startColId == other.colIdAt(1));
}
