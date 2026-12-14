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

// The environment of the formula of column *colPos* of the table *tableId*,
// compiled for the table's first data row.
FormulaCompiler::Environment environmentFor(const DocumentModel& document, EntityId tableId, int colPos = 2)
{
    FormulaCompiler::Environment env;
    env.document = &document;
    const Table* table = document.tableById(tableId);
    env.where = Location{tableId, table != nullptr ? table->firstBodyRow() : 0, colPos};
    return env;
}

// Compiles *source* as the formula of column C of the fixture table and
// returns the template.
std::string compileText(FormulaFixture& fixture, std::string_view source)
{
    const CompileResult result = FormulaCompiler::compile(source, environmentFor(fixture.model, fixture.tableId));
    INFO(result.error);
    REQUIRE(result.ok);
    return result.ir.text;
}

// The titles *titles* in the header row of *table*.
void setTitles(Table& table, std::initializer_list<std::string_view> titles)
{
    int col = 0;
    for (const std::string_view title : titles) {
        table.cellOrCreate(table.rowIdAt(0), table.colIdAt(col++)).value = CellValue::text(std::string(title));
    }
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
    REQUIRE(JsTokenizer::tokenize("// A0 B1\n/* C2 */ 0x1F 1_000 3.5e-2 42n 收入表", tokens, &error));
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

    SECTION("a cell is named by its coordinates: an absolute reference")
    {
        CHECK(compileText(fixture, "B1 + C1 * 0.13") == "__C(0) + __C(1) * 0.13");
        CHECK(compileText(fixture, "SUM(B1:B8)") == "SUM(__R(0))");
        CHECK(compileText(fixture, "IF(C1 >= 60, \"及格\", \"不及格\")") == "IF(__C(0) >= 60, \"及格\", \"不及格\")");
        // Lower case is a variable, never a coordinate.
        CHECK(compileText(fixture, "a1 + b2") == "a1 + b2");
        const CompileResult r = compile("B1 + C1 * 0.13");
        REQUIRE(r.ok);
        REQUIRE(r.ir.refs.size() == 2);
        CHECK(r.ir.refs[0].kind == RefSlot::Kind::CellAbs);
        CHECK(r.ir.refs[0].rowId == fixture.table->rowIdAt(1));
        CHECK(r.ir.refs[0].colId == fixture.table->colIdAt(1));
        CHECK(r.ir.refs[0].isSingleValue());
        CHECK(r.ir.refs[1].colId == fixture.table->colIdAt(2));
        CHECK_FALSE(r.ir.blockMode);
        CHECK_FALSE(r.ir.usesVolatile);

        // The header row is row 0: A0 names its cell like any other, and the
        // row it names is the table's first row.
        CHECK(compileText(fixture, "A0 + B1") == "__C(0) + __C(1)");
        const CompileResult header = compile("A0");
        REQUIRE(header.ok);
        REQUIRE(header.ir.refs.size() == 1);
        CHECK(header.ir.refs[0].kind == RefSlot::Kind::CellAbs);
        CHECK(header.ir.refs[0].rowId == fixture.table->rowIdAt(0));
        CHECK(header.ir.refs[0].colId == fixture.table->colIdAt(0));

        // The lock marks of the classic spreadsheet are gone (doc 04 section
        // 2.4): "A$2" is column A two data rows up, and "$A$1" an ordinary
        // name that nothing declares.
        CHECK(compileText(fixture, "$A$1 + A$2 + $B3") == "$A$1 + __C(0) + $B3");
        REQUIRE(compile("A$2").ir.refs.size() == 1);
        CHECK(compile("A$2").ir.refs[0].kind == RefSlot::Kind::ColRel);
        CHECK(compile("A$2").ir.refs[0].rowDelta == -2);
    }

    SECTION("never inside literals, comments, property names or keys")
    {
        CHECK(compileText(fixture, "'A0' + \"B1:B4\"") == "'A0' + \"B1:B4\"");
        CHECK(compileText(fixture, "\"B$1\" + '余额$-1'") == "\"B$1\" + '余额$-1'");
        CHECK(compileText(fixture, "`总计: ${SUM(B1:B4)}元`") == "`总计: ${SUM(__R(0))}元`");
        CHECK(compileText(fixture, "// B1\nC3 /* D3 */") == "// B1\n__C(0) /* D3 */");
        CHECK(compileText(fixture, "text.match(/ORD-(\\d+)/)") == "text.match(/ORD-(\\d+)/)");
        CHECK(compileText(fixture, "data.B1 + obj?.A0 + item.单价") == "data.B1 + obj?.A0 + item.单价");
        CHECK(compileText(fixture, "({ B1: 100, 单价: 50, v: C2 })") == "({ B1: 100, 单价: 50, v: __C(0) })");
        CHECK(compileText(fixture, "A1?.match(/x/)?.[1] ?? \"无订单号\"") == "__C(0)?.match(/x/)?.[1] ?? \"无订单号\"");
    }

    SECTION("never where a local name shadows it")
    {
        CHECK(compileText(fixture, "{ const B1 = 10; return B1 * 2; }") == "{ const B1 = 10; return B1 * 2; }");
        CHECK(compileText(fixture, "(b2) => b2 * 2") == "(b2) => b2 * 2");
        CHECK(compileText(fixture, "B1 => B1 + C2") == "B1 => B1 + __C(0)");
        CHECK(compileText(fixture, "x => x + B1") == "x => x + __C(0)");
        // The same for the names of columns.
        CHECK(compileText(fixture, "{ const 数量 = 5; return 数量 * 单价; }") == "{ const 数量 = 5; return 数量 * __C(0); }");
        CHECK(compileText(fixture, "(单价) => 单价 * 2") == "(单价) => 单价 * 2");
        CHECK(compileText(fixture, "function f(数量, { 单价 }) { return 数量 * 单价; } 金额")
            == "function f(数量, { 单价 }) { return 数量 * 单价; } __C(0)");
        // A default value is evaluated, so C2 there is a reference; only the
        // bound names are locals.
        CHECK(compileText(fixture, "const { a1, b: c2 = C2 } = obj; B1") == "const { a1, b: c2 = __C(0) } = obj; __C(1)");
        CHECK(compileText(fixture, "const [b2, [c3]] = arr; D3") == "const [b2, [c3]] = arr; __C(0)");
        CHECK(compileText(fixture, "try { x } catch (e1) { e1 } B1") == "try { x } catch (e1) { e1 } __C(0)");
        CHECK(compileText(fixture, "for (const 数量 of list) { 数量 } 金额") == "for (const 数量 of list) { 数量 } __C(0)");
        CHECK(compileText(fixture, "for (数量 of list) { 数量 } 金额") == "for (数量 of list) { 数量 } __C(0)");
        CHECK(compileText(fixture, "class B1 { m(C2) { return C2; } } D3") == "class B1 { m(C2) { return C2; } } __C(0)");
    }

    SECTION("colons that are not range separators")
    {
        // A conditional's colon, and a range inside its true branch.
        CHECK(compileText(fixture, "x ? B1 : C2") == "x ? __C(0) : __C(1)");
        CHECK(compileText(fixture, "x ? B1:C2 : D3") == "x ? __R(0) : __C(1)");
        CHECK(compileText(fixture, "x ? B1 : C2, y") == "x ? __C(0) : __C(1), y");
        // Nested conditionals: the first colon closes the inner question.
        CHECK(compileText(fixture, "a ? b ? x1 : y2 : z") == "a ? b ? x1 : y2 : z");
        // Labels, switch cases and object keys.
        CHECK(compileText(fixture, "{ loop1: for (;;) { break loop1; } }") == "{ loop1: for (;;) { break loop1; } }");
        CHECK(compileText(fixture, "{ B1: for (;;) { break B1; } }") == "{ B1: for (;;) { break B1; } }");
        CHECK(compileText(fixture, "switch (x) { case B1: return C2; case 3: return 4; default: return D3; }")
            == "switch (x) { case __C(0): return __C(1); case 3: return 4; default: return __C(2); }");
        CHECK(compileText(fixture, "({ 2: 3, a: x ? 1 : 2 })") == "({ 2: 3, a: x ? 1 : 2 })");
        CHECK(compileText(fixture, "({ a: x ? { b: B1 } : { b: C2 } })") == "({ a: x ? { b: __C(0) } : { b: __C(1) } })");
        // Column ranges where nothing else claims the colon.
        CHECK(compileText(fixture, "SUM(B:B)") == "SUM(__R(0))");
        CHECK(compileText(fixture, "SUM(B:D) + SUM(数量:金额)") == "SUM(__R(0)) + SUM(__R(1))");
        CHECK(compileText(fixture, "ALL(B:B)") == "__R(0)");
    }

    SECTION("statement blocks")
    {
        const CompileResult block = compile("{\n  const rows = B1:C8.rows;\n  return rows.length + 数量;\n}");
        REQUIRE(block.ok);
        CHECK(block.ir.blockMode);
        CHECK(block.ir.text == "{\n  const rows = __R(0).rows;\n  return rows.length + __C(1);\n}");
        const CompileResult statements = compile("const a = B1; return a * 2;");
        REQUIRE(statements.ok);
        CHECK(statements.ir.blockMode);
        CHECK(statements.ir.text == "const a = __C(0); return a * 2;");
    }

    SECTION("volatile functions and reserved names are noticed")
    {
        CompileResult result = compile("RAND() + B1 + NOW()");
        REQUIRE(result.ok);
        CHECK(result.ir.usesVolatile);
        result = compile("NOW + B1"); // not a call
        REQUIRE(result.ok);
        CHECK_FALSE(result.ir.usesVolatile);
        CHECK(result.ir.text == "NOW + __C(0)");
        CHECK_FALSE(compile("__C(0)").ok);
        CHECK_FALSE(compile("B1 + __T1").ok);
        CHECK_FALSE(compile("   ").ok);
        CHECK_FALSE(compile("'unterminated").ok);
    }

    SECTION("names outside the table stay compilable and become dangling")
    {
        const CompileResult result = compile("Z98 + B1");
        REQUIRE(result.ok);
        CHECK(result.ir.refs[0].rowId == kInvalidId);
        CHECK(result.ir.refs[0].colId == kInvalidId);
        CHECK(result.ir.refs[1].rowId != kInvalidId);
        // A column letter beyond the last column is nobody's column.
        CHECK(compile("Z + 1").ir.refs.empty());
    }
}

TEST_CASE("A column formula reads its own table relative to the row it computes", "[formula][compiler]")
{
    FormulaFixture fixture;
    const auto compile = [&](std::string_view source) { return FormulaCompiler::compile(source, environmentFor(fixture.model, fixture.tableId)); };
    const auto ref = [&](std::string_view source, std::size_t index = 0) {
        const CompileResult result = compile(source);
        INFO(result.error);
        REQUIRE(result.ok);
        REQUIRE(result.ir.refs.size() > index);
        return result.ir.refs[index];
    };

    SECTION("by title or by letter, in the row being computed")
    {
        CHECK(compileText(fixture, "数量 * 单价 * (1 - 0.1)") == "__C(0) * __C(1) * (1 - 0.1)");
        CHECK(compileText(fixture, "A + B * 0.13") == "__C(0) + __C(1) * 0.13");
        CHECK(compileText(fixture, "E + AA") == "__C(0) + AA"); // the table has no column AA

        const RefSlot title = ref("数量");
        CHECK(title.kind == RefSlot::Kind::ColRel);
        CHECK(title.tableId == fixture.tableId);
        CHECK(title.colId == fixture.table->colIdAt(0));
        CHECK(title.rowDelta == 0);
        CHECK(title.useHeaderName);
        CHECK(title.isSingleValue());
        const RefSlot letter = ref("A");
        CHECK(letter.kind == RefSlot::Kind::ColRel);
        CHECK(letter.colId == fixture.table->colIdAt(0));
        CHECK_FALSE(letter.useHeaderName);
        // Column E has no title: its letter names it.
        CHECK(ref("E").colId == fixture.table->colIdAt(4));

        // A title that collides with a JavaScript global or is no identifier
        // has to be bracketed (doc 04 section 2.4).
        CHECK(compileText(fixture, "[含 空格] * 2") == "__C(0) * 2");
        CHECK(ref("[含 空格]").colId == fixture.table->colIdAt(5));
        CHECK(compile("Date").ir.refs.empty()); // the global, not a column
        CHECK(compile("折扣").ir.refs.empty()); // no column of the table: an ordinary name

        // Lower case is a variable, never a column.
        CHECK(compileText(fixture, "x => x > 100") == "x => x > 100");
        CHECK(compile("a + b").ir.refs.empty());

        // A cell name keeps its meaning: B1 is the cell, not the column B.
        CHECK(ref("B1").kind == RefSlot::Kind::CellAbs);
    }

    SECTION("with a row offset")
    {
        CHECK(compileText(fixture, "(余额$1 ?? 0) + 数量 - 单价") == "(__C(0) ?? 0) + __C(1) - __C(2)");
        // Positive counts data rows up, negative down; zero is the row itself.
        CHECK(ref("余额$1").rowDelta == -1);
        CHECK(ref("余额$2").rowDelta == -2);
        CHECK(ref("余额$-1").rowDelta == 1);
        CHECK(ref("余额$-2").rowDelta == 2);
        CHECK(ref("余额$0").rowDelta == 0);
        CHECK(ref("余额$-12").rowDelta == 12);
        const RefSlot letter = ref("E$1");
        CHECK(letter.kind == RefSlot::Kind::ColRel);
        CHECK(letter.colId == fixture.table->colIdAt(4));
        CHECK(letter.rowDelta == -1);
        CHECK(compileText(fixture, "(余额$1 ?? 0) + 数量") == "(__C(0) ?? 0) + __C(1)");
        const RefSlot bracketed = ref("[含 空格]$-2");
        CHECK(bracketed.kind == RefSlot::Kind::ColRel);
        CHECK(bracketed.colId == fixture.table->colIdAt(5));
        CHECK(bracketed.rowDelta == 2);
        CHECK(bracketed.useHeaderName);

        // The offset is glued to the name; with a blank in between it is not
        // one, and a subtraction is the ordinary minus.
        CHECK(compileText(fixture, "余额 - 1") == "__C(0) - 1");
        CHECK(compileText(fixture, "B - 1") == "__C(0) - 1");
        CHECK(compile("余额 $1").ir.refs.size() == 1);
        CHECK(compile("余额 $1").ir.refs[0].rowDelta == 0);

        // Titles that need brackets, offsets included.
        Table& params = fixture.model.addTable(fixture.sheetId, "参数", 500.0, 0.0, 6, 3);
        setTitles(params, {"Date", "2026 单价", "含 空格"});
        FormulaCompiler::Environment env;
        env.document = &fixture.model;
        env.where = Location{params.id(), params.firstBodyRow(), 2};
        env.globalNames = &FormulaRuntime::globalNames();
        const auto in = [&](std::string_view source) {
            const CompileResult result = FormulaCompiler::compile(source, env);
            INFO(result.error);
            REQUIRE(result.ok);
            return result.ir;
        };
        REQUIRE(in("[Date]$1 + [2026 单价] + [含 空格]$-1").refs.size() == 3);
        CHECK(in("[Date]$1").refs[0].kind == RefSlot::Kind::ColRel);
        CHECK(in("[Date]$1").refs[0].colId == params.colIdAt(0));
        CHECK(in("[Date]$1").refs[0].rowDelta == -1);
        CHECK(in("[2026 单价]").refs[0].colId == params.colIdAt(1));
        CHECK(in("[含 空格]$-1").refs[0].rowDelta == 1);
        // Bare, they are JavaScript's own: Date the global, "2026 单价" a
        // number and a name.
        CHECK(in("Date.getFullYear()").refs.empty());
        CHECK(in("2026 单价").refs.empty());
        // After a dot, a bracketed name is a property name like any other;
        // where an expression may start it names the column.
        CHECK(in("obj?.[Date]").refs.empty());
        REQUIRE(in("[Date] + 1").refs.size() == 1);

        // Array literals are array literals, whoever the columns are titled:
        // no column is titled "", and a number in brackets is a number.
        CHECK(in("let a = []; a.push(1); return a.length;").refs.empty());
        CHECK(in("[1, 2].map(x => x * 2)").refs.empty());
        CHECK(in("[0] + 1").refs.empty());
    }
}

TEST_CASE("Qualified references and whole columns", "[formula][compiler]")
{
    FormulaFixture fixture;
    Table& income = fixture.model.addTable(fixture.sheetId, "收入表", 500.0, 0.0, 8, 3);
    setTitles(income, {"一月", "二月"});
    Table& budget = fixture.model.addTable(fixture.sheetId, "2026 预算", 500.0, 400.0, 4, 2);
    setTitles(budget, {"额度"});
    Sheet& second = fixture.model.addSheet("明细页");
    Table& detail = fixture.model.addTable(second.id, "收入表", 0.0, 0.0, 5, 2);

    const auto compileIn = [&](EntityId tableId, std::string_view source) {
        return FormulaCompiler::compile(source, environmentFor(fixture.model, tableId));
    };
    const auto at = [&](EntityId tableId, std::string_view source) {
        const CompileResult result = compileIn(tableId, source);
        INFO(result.error);
        REQUIRE(result.ok);
        return result.ir;
    };

    SECTION("cells of another table are named with the table")
    {
        const FormulaIr ir = at(fixture.tableId, "收入表::B1:B7.filter(x => x > 100).avg()");
        CHECK(ir.text == "__R(0).filter(x => x > 100).avg()");
        REQUIRE(ir.refs.size() == 1);
        CHECK(ir.refs[0].tableId == income.id());
        CHECK(ir.refs[0].explicitTable);
        CHECK(ir.refs[0].kind == RefSlot::Kind::RangeAbs);
        CHECK_FALSE(ir.refs[0].isSingleValue());

        const FormulaIr quoted = at(fixture.tableId, "'2026 预算'::B1 * 1.05");
        REQUIRE(quoted.refs.size() == 1);
        CHECK(quoted.refs[0].tableId == budget.id());
        CHECK(quoted.refs[0].kind == RefSlot::Kind::CellAbs);
        CHECK(quoted.refs[0].rowId == budget.rowIdAt(1));
        CHECK(quoted.refs[0].colId == budget.colIdAt(1));
        const Location here{fixture.tableId, fixture.table->firstBodyRow(), 2};
        CHECK(FormulaCompiler::renderSource(fixture.model, quoted, here) == "'2026 预算'::B1 * 1.05");

        // Across sheets the full path is needed; the short name stays ambiguous.
        const FormulaIr cross = at(fixture.tableId, "明细页::收入表::B1");
        REQUIRE(cross.refs.size() == 1);
        CHECK(cross.refs[0].tableId == detail.id());
        const FormulaIr ambiguous = at(fixture.tableId, "收入表::B1");
        REQUIRE(ambiguous.refs.size() == 1);
        CHECK(ambiguous.refs[0].tableId == income.id()); // the same sheet wins
    }

    SECTION("a column of another table is read as a whole")
    {
        const FormulaIr ir = at(fixture.tableId, "收入表::B.sum() + 收入表::[一月].count() + '2026 预算'::[额度].max()");
        CHECK(ir.text == "__R(0).sum() + __R(1).count() + __R(2).max()");
        REQUIRE(ir.refs.size() == 3);
        for (const RefSlot& ref : ir.refs) {
            CHECK(ref.kind == RefSlot::Kind::ColRange);
            CHECK(ref.explicitTable);
        }
        CHECK(ir.refs[0].startColId == income.colIdAt(1));
        CHECK(ir.refs[0].endColId == income.colIdAt(1));
        CHECK_FALSE(ir.refs[0].useHeaderName);
        CHECK(ir.refs[1].startColId == income.colIdAt(0));
        CHECK(ir.refs[1].useHeaderName);
        CHECK(ir.refs[2].tableId == budget.id());
        CHECK(ir.refs[2].startColId == budget.colIdAt(0));
        // A single column by its letter is spelled "B:B", by its title "[一月]".
        CHECK(FormulaCompiler::renderSource(fixture.model, ir, Location{fixture.tableId, 1, 2})
            == "收入表::B:B.sum() + 收入表::[一月].count() + '2026 预算'::[额度].max()");
    }

    SECTION("whole columns cover the body only, ALL also the bands")
    {
        const Location inIncome{income.id(), income.firstBodyRow(), 2};
        const FormulaIr body = at(income.id(), "B:B.sum()");
        REQUIRE(body.refs.size() == 1);
        CHECK(body.refs[0].kind == RefSlot::Kind::ColRange);
        const auto bodyBounds = FormulaCompiler::resolveReference(fixture.model, body.refs[0], inIncome);
        REQUIRE(bodyBounds.has_value());
        CHECK(bodyBounds->row1 == 1);
        CHECK(bodyBounds->row2 == 7);
        CHECK(bodyBounds->col1 == 1);
        CHECK(bodyBounds->col2 == 1);
        CHECK(FormulaCompiler::renderSource(fixture.model, body, inIncome) == "B:B.sum()");

        const FormulaIr all = at(income.id(), "ALL(B:B).sum()");
        REQUIRE(all.refs.size() == 1);
        CHECK(all.refs[0].includeBands);
        const auto allBounds = FormulaCompiler::resolveReference(fixture.model, all.refs[0], inIncome);
        REQUIRE(allBounds.has_value());
        CHECK(allBounds->row1 == 0);
        CHECK(allBounds->row2 == 7);

        // By title, and several columns wide.
        const FormulaIr titled = at(income.id(), "一月:二月.count()");
        REQUIRE(titled.refs.size() == 1);
        const auto titledBounds = FormulaCompiler::resolveReference(fixture.model, titled.refs[0], inIncome);
        REQUIRE(titledBounds.has_value());
        CHECK(titledBounds->row1 == 1);
        CHECK(titledBounds->row2 == 7);
        CHECK(titledBounds->col1 == 0);
        CHECK(titledBounds->col2 == 1);
        CHECK(FormulaCompiler::renderSource(fixture.model, titled, inIncome) == "一月:二月.count()");
        const FormulaIr letters = at(income.id(), "A:B.count()");
        CHECK(FormulaCompiler::renderSource(fixture.model, letters, inIncome) == "A:B.count()");

        // The columns of the formula's own table by their titles are relative
        // to the row being computed; a title of another table is nobody's.
        const FormulaIr own = at(income.id(), "一月 * 二月");
        REQUIRE(own.refs.size() == 2);
        CHECK(own.refs[0].kind == RefSlot::Kind::ColRel);
        CHECK(own.refs[0].colId == income.colIdAt(0));
        CHECK(own.refs[0].useHeaderName);
        CHECK(at(fixture.tableId, "一月").refs.empty());
    }
}

TEST_CASE("Reference text is built for the column formula editor", "[formula][compiler]")
{
    FormulaFixture fixture;
    Table& income = fixture.model.addTable(fixture.sheetId, "收入", 0.0, 300.0, 8, 3);
    setTitles(income, {"项目", "金额"});
    Table& budget = fixture.model.addTable(fixture.sheetId, "2026 预算", 0.0, 600.0, 4, 2);
    // The formula of column C of the fixture table, for its first data row.
    const Location here{fixture.tableId, 1, 2};

    using Compiler = FormulaCompiler;
    using Rect = Compiler::CellRect;
    SECTION("cells and rectangles, by their names")
    {
        CHECK(Compiler::referenceText(fixture.model, here, fixture.tableId, Rect{1, 1, 1, 1}) == "B1");
        CHECK(Compiler::referenceText(fixture.model, here, fixture.tableId, Rect{1, 1, 3, 2}) == "B1:C3");
        CHECK(Compiler::referenceText(fixture.model, here, income.id(), Rect{0, 0, 0, 0}) == "收入::A0");
        CHECK(Compiler::referenceText(fixture.model, here, income.id(), Rect{0, 0, 2, 1}, true) == "收入::A0:B2");
        CHECK(Compiler::referenceText(fixture.model, here, fixture.tableId, Rect{0, 0, 0, 0}, true) == "数据::A0");
        CHECK(Compiler::referenceText(fixture.model, here, budget.id(), Rect{0, 0, 0, 0}) == "'2026 预算'::A0");
        // A sheet qualifier when the table lives on another sheet.
        Sheet& other = fixture.model.addSheet("明细页");
        Table& detail = fixture.model.addTable(other.id, "收入", 0.0, 0.0, 4, 2);
        CHECK(Compiler::referenceText(fixture.model, here, detail.id(), Rect{0, 0, 0, 0}) == "明细页::收入::A0");
        // Outside the table: nothing to insert.
        CHECK(Compiler::referenceText(fixture.model, here, income.id(), Rect{0, 0, 9, 0}).empty());
        CHECK(Compiler::referenceText(fixture.model, here, kInvalidId, Rect{0, 0, 0, 0}).empty());

        // What it builds is what the compiler reads back.
        const std::string text = Compiler::referenceText(fixture.model, here, income.id(), Rect{1, 1, 4, 2}) + ".sum() * "
            + Compiler::referenceText(fixture.model, here, budget.id(), Rect{2, 1, 2, 1});
        const CompileResult compiled = FormulaCompiler::compile(text, environmentFor(fixture.model, fixture.tableId));
        INFO(text);
        INFO(compiled.error);
        REQUIRE(compiled.ok);
        CHECK(text == "收入::B1:C4.sum() * '2026 预算'::B2");
        CHECK(FormulaCompiler::renderSource(fixture.model, compiled.ir, here) == text);
        REQUIRE(compiled.ir.refs.size() == 2);
        CHECK(compiled.ir.refs[1].kind == RefSlot::Kind::CellAbs);
    }

    SECTION("whole columns, and the columns of the formula's own table relative to the row")
    {
        Rect columns{0, 1, 0, 2};
        columns.wholeColumns = true;
        CHECK(Compiler::referenceText(fixture.model, here, fixture.tableId, columns) == "B:C");
        CHECK(Compiler::referenceText(fixture.model, here, income.id(), columns) == "收入::B:C");
        Rect one{0, 1, 0, 1};
        one.wholeColumns = true;
        CHECK(Compiler::referenceText(fixture.model, here, income.id(), one) == "收入::[金额]");
        CHECK(Compiler::referenceText(fixture.model, here, budget.id(), one) == "'2026 预算'::B:B"); // no title: the letter

        // The relative reference to a column of the formula's own table: its
        // title when it has one, else its letter; with the row offset.
        CHECK(Compiler::columnReferenceText(fixture.model, here, 0) == "数量");
        CHECK(Compiler::columnReferenceText(fixture.model, here, 0, -1) == "数量$1");
        CHECK(Compiler::columnReferenceText(fixture.model, here, 0, -2) == "数量$2");
        CHECK(Compiler::columnReferenceText(fixture.model, here, 0, 1) == "数量$-1");
        CHECK(Compiler::columnReferenceText(fixture.model, here, 4) == "E");
        CHECK(Compiler::columnReferenceText(fixture.model, here, 4, -1) == "E$1");
        CHECK(Compiler::columnReferenceText(fixture.model, here, 5, -1) == "[含 空格]$1");
        CHECK(Compiler::columnReferenceText(fixture.model, here, 9).empty());
        // A title that is a JavaScript word or a global needs brackets; the
        // sandbox's globals are known once a sandbox exists.
        CHECK(Compiler::columnReferenceText(fixture.model, here, 2) == "金额");
        CHECK_FALSE(Compiler::titleNeedsBrackets("金额", FormulaRuntime::globalNames()));
        CHECK_FALSE(Compiler::titleNeedsBrackets("Date", {}));
        DocumentValueSource source(fixture.model);
        FormulaRuntime runtime(source);
        CHECK(Compiler::titleNeedsBrackets("Date", FormulaRuntime::globalNames()));
        CHECK(Compiler::titleNeedsBrackets("Math", FormulaRuntime::globalNames()));
        CHECK(Compiler::titleNeedsBrackets("SUM", FormulaRuntime::globalNames()));
        CHECK_FALSE(Compiler::titleNeedsBrackets("金额", FormulaRuntime::globalNames()));
        CHECK(Compiler::titleNeedsBrackets("if", FormulaRuntime::globalNames()));
        CHECK(Compiler::titleNeedsBrackets("2026 单价", FormulaRuntime::globalNames()));
        CHECK(Compiler::titleNeedsBrackets("B1", FormulaRuntime::globalNames()));
    }
}

TEST_CASE("IFERROR arguments become thunks and render back", "[formula][compiler]")
{
    FormulaFixture fixture;
    const auto env = environmentFor(fixture.model, fixture.tableId);
    const CompileResult result = FormulaCompiler::compile("IFERROR (B1 / C1, \"x\") + ISERROR(D1)", env);
    INFO(result.error);
    REQUIRE(result.ok);
    CHECK(result.ir.text == "IFERROR__T1 (__C(0) / __C(1)__T2, \"x\"__T3) + ISERROR__T1(__C(2)__T3)");
    CHECK(FormulaCompiler::executable(result.ir) == "__iferror(() => (__C(0) / __C(1)), () => ( \"x\")) + __iserror(() =>(__C(2)))");
    const std::string rendered = FormulaCompiler::renderSource(fixture.model, result.ir, env.where);
    CHECK(rendered == "IFERROR (B1 / C1, \"x\") + ISERROR(D1)");

    // The relative columns of the formula's own table read the same way.
    const CompileResult relative = FormulaCompiler::compile("IFERROR(数量 / 单价, 0)", env);
    REQUIRE(relative.ok);
    CHECK(FormulaCompiler::executable(relative.ir) == "__iferror(() =>(__C(0) / __C(1)), () => ( 0))");
    CHECK(FormulaCompiler::renderSource(fixture.model, relative.ir, env.where) == "IFERROR(数量 / 单价, 0)");

    // Nested calls keep their own argument lists.
    const CompileResult nested = FormulaCompiler::compile("IFERROR(IFNA(B1, 0), f(C1, 2))", env);
    REQUIRE(nested.ok);
    CHECK(FormulaCompiler::executable(nested.ir) == "__iferror(() =>(__ifna(() =>(__C(0)), () => ( 0))), () => ( f(__C(1), 2)))");
    CHECK(FormulaCompiler::renderSource(fixture.model, nested.ir, env.where) == "IFERROR(IFNA(B1, 0), f(C1, 2))");

    // Commas inside parentheses, including arrow parameters, belong to the
    // argument and do not split the thunk.
    const CompileResult nestedCommas = FormulaCompiler::compile("IFERROR(f(B1, C1) * ((a, b) => a)(D1, 2), \"x\")", env);
    REQUIRE(nestedCommas.ok);
    CHECK(FormulaCompiler::executable(nestedCommas.ir)
        == "__iferror(() =>(f(__C(0), __C(1)) * ((a, b) => a)(__C(2), 2)), () => ( \"x\"))");
    CHECK(FormulaCompiler::renderSource(fixture.model, nestedCommas.ir, env.where) == "IFERROR(f(B1, C1) * ((a, b) => a)(D1, 2), \"x\")");

    // A user variable named IFERROR is an ordinary identifier.
    const CompileResult shadowed = FormulaCompiler::compile("const IFERROR = f; IFERROR(B1, 2)", env);
    REQUIRE(shadowed.ok);
    CHECK(shadowed.ir.text == "const IFERROR = f; IFERROR(__C(0), 2)");
}

TEST_CASE("IR round-trips through JSON and exposes pill positions", "[formula][compiler]")
{
    FormulaFixture fixture;
    const Table& params = fixture.model.addTable(fixture.sheetId, "参数表", 500.0, 0.0, 4, 2);
    const auto env = environmentFor(fixture.model, fixture.tableId);
    const CompileResult result = FormulaCompiler::compile("(余额$1 ?? 参数表::B1) + 数量 - 单价", env);
    INFO(result.error);
    REQUIRE(result.ok);
    CHECK(result.ir.text == "(__C(0) ?? __C(1)) + __C(2) - __C(3)");

    // The stored form of doc 04 section 3.1.
    const Json json = result.ir.toJson();
    CHECK(json["version"].toInt() == 2);
    CHECK(json["mode"].toString() == "expr");
    CHECK(json["template"].toString() == "(__C(0) ?? __C(1)) + __C(2) - __C(3)");
    REQUIRE(json["refs"].size() == 4);
    CHECK(json["refs"][0]["slot"].toInt() == 0);
    CHECK(json["refs"][0]["kind"].toString() == "col_rel");
    CHECK(json["refs"][0]["table_id"].toInt() == static_cast<std::int64_t>(fixture.tableId));
    CHECK(json["refs"][0]["col_id"].toInt() == static_cast<std::int64_t>(fixture.table->colIdAt(3)));
    CHECK(json["refs"][0]["row_delta"].toInt() == -1);
    CHECK(json["refs"][0]["use_header_name"].toBool());
    CHECK(json["refs"][1]["kind"].toString() == "cell_abs");
    CHECK(json["refs"][1]["explicit_table"].toBool());
    CHECK(json["refs"][1]["row_id"].toInt() != 0);
    CHECK(json["refs"][2]["kind"].toString() == "col_rel");
    CHECK(json["refs"][2]["row_delta"].toInt() == 0);
    CHECK(json["refs"][3]["col_id"].toInt() == static_cast<std::int64_t>(fixture.table->colIdAt(1)));

    const auto back = FormulaIr::parse(result.ir.serialize());
    REQUIRE(back.has_value());
    CHECK(back->toJson() == json);
    CHECK(back->refs[0].rowDelta == -1);
    // Only an IR of this version can be read: a version 1 file holds none.
    CHECK_FALSE(FormulaIr::parse("{\"version\":1,\"template\":\"__C(0)\",\"refs\":[]}").has_value());
    CHECK_FALSE(FormulaIr::parse("{\"version\":99}").has_value());
    CHECK_FALSE(FormulaIr::parse("not json").has_value());

    std::string rendered;
    const auto pills = FormulaCompiler::pillSpans(fixture.model, result.ir, env.where, &rendered);
    REQUIRE(pills.size() == 4);
    for (std::size_t i = 0; i < pills.size(); ++i) {
        CHECK(pills[i].slot == static_cast<int>(i));
    }
    const std::string expected[]{"余额$1", "参数表::B1", "数量", "单价"};
    for (std::size_t i = 0; i < pills.size(); ++i) {
        CHECK(rendered.substr(pills[i].start, pills[i].length) == expected[i]);
    }
    CHECK(rendered == "(余额$1 ?? 参数表::B1) + 数量 - 单价");

    // A table that goes away turns the reference to it into #REF! in the text
    // (doc 04 section 3.2).
    REQUIRE(fixture.model.removeObject(params.id()));
    CHECK(FormulaCompiler::renderSource(fixture.model, result.ir, env.where) == "(余额$1 ?? #REF!) + 数量 - 单价");
}

TEST_CASE("A column formula copied to another column takes its relative columns along", "[formula][compiler]")
{
    FormulaFixture fixture;
    fixture.model.addTable(fixture.sheetId, "参数表", 500.0, 0.0, 4, 2);
    const CompileResult result
        = FormulaCompiler::compile("数量 + B$1 + 参数表::B1 + SUM(B:B)", environmentFor(fixture.model, fixture.tableId, 1));
    INFO(result.error);
    REQUIRE(result.ok);
    REQUIRE(result.ir.refs.size() == 4);

    const ColumnKey from{fixture.tableId, fixture.table->colIdAt(1)};
    const ColumnKey to{fixture.tableId, fixture.table->colIdAt(3)};
    const FormulaIr moved = FormulaCompiler::shifted(fixture.model, result.ir, from, to);
    const Location atTarget{fixture.tableId, 1, 3};
    CHECK(FormulaCompiler::renderSource(fixture.model, moved, atTarget) == "金额 + D$1 + 参数表::B1 + SUM(D:D)");
    CHECK(moved.refs[0].kind == RefSlot::Kind::ColRel);
    CHECK(moved.refs[0].colId == fixture.table->colIdAt(2)); // A followed by two columns
    CHECK(moved.refs[1].colId == fixture.table->colIdAt(3));
    CHECK(moved.refs[1].rowDelta == -1);
    CHECK(moved.refs[2].kind == RefSlot::Kind::CellAbs); // a named cell stays where it is
    CHECK(moved.refs[2].tableId != fixture.tableId);
    CHECK(moved.refs[3].kind == RefSlot::Kind::ColRange);
    CHECK(moved.refs[3].startColId == fixture.table->colIdAt(3));
    CHECK(moved.refs[3].endColId == fixture.table->colIdAt(3));

    // What leaves the table is dangling.
    const CompileResult wide = FormulaCompiler::compile("数量 + 单价", environmentFor(fixture.model, fixture.tableId, 0));
    REQUIRE(wide.ok);
    const FormulaIr out = FormulaCompiler::shifted(fixture.model, wide.ir, ColumnKey{fixture.tableId, fixture.table->colIdAt(0)},
        ColumnKey{fixture.tableId, fixture.table->colIdAt(5)});
    CHECK(out.refs[1].colId == kInvalidId);
    // Column A landed in F, whose title needs brackets.
    CHECK(FormulaCompiler::renderSource(fixture.model, out, Location{fixture.tableId, 1, 5}) == "[含 空格] + #REF!");

    // Copying into another table: the relative columns follow there.
    Table& other = fixture.model.addTable(fixture.sheetId, "其它", 0.0, 600.0, 10, 6);
    const FormulaIr copied = FormulaCompiler::shifted(fixture.model, wide.ir, ColumnKey{fixture.tableId, fixture.table->colIdAt(0)},
        ColumnKey{other.id(), other.colIdAt(1)});
    CHECK(copied.refs[0].tableId == other.id());
    CHECK(copied.refs[0].colId == other.colIdAt(1));
    CHECK(copied.refs[1].colId == other.colIdAt(2));

    // The ids of a copied table are passed through a map as they are.
    const EntityId otherId = other.id();
    const FormulaIr translated = FormulaCompiler::translated(result.ir,
        [otherId](EntityId id) { return id == otherId ? EntityId{7} : EntityId{9}; });
    CHECK(translated.refs[0].tableId == 9);
    CHECK(translated.refs[2].tableId == 9);
}

TEST_CASE("A formula whose JavaScript does not parse does not compile", "[formula][compiler]")
{
    FormulaFixture fixture;
    const Location where{fixture.tableId, 1, 2};
    for (const char* bad : {"SUM(", "数量 +", "数量 +* 2", "{ return 数量", "})", "数量 数量"}) {
        const CompileResult result = fixture.engine->compile(where, bad);
        INFO(bad);
        CHECK_FALSE(result.ok);
        CHECK_FALSE(result.error.empty());
    }
    CHECK(fixture.engine->compile(where, "数量 * 单价").ok);
    CHECK(fixture.engine->compile(where, "{ return 数量 * 单价; }").ok);
    // The references survive the syntax error, so that the editor keeps them coloured.
    const CompileResult half = fixture.engine->compile(where, "数量 + (单价");
    REQUIRE_FALSE(half.ok);
    REQUIRE(half.ir.refs.size() == 2);
    REQUIRE(half.sourceSpans.size() == 2);
    CHECK_FALSE(fixture.setFormula(2, "数量 + (单价"));
    CHECK(fixture.lastError.find("#SYNTAX!") != std::string::npos);
    // Stored all the same: the column shows the error where the formula goes wrong.
    CHECK(fixture.table->cols[2].isFormula());
    CHECK(fixture.value(1, 2).errorCode() == ErrorCode::Syntax);
}
