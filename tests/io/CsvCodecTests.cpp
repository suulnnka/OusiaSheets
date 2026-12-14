#include <catch2/catch_all.hpp>

#include "io/CsvCodec.h"
#include "core/model/Document.h"
#include "core/types/CellFormat.h"

#include <algorithm>
#include <string>
#include <vector>

using namespace ousia;
using namespace ousia::core;

namespace {

std::vector<std::vector<std::string>> parsed(const std::string& text, char separator = 0, bool hasHeader = true)
{
    io::DelimitedFormat format;
    format.separator = separator;
    format.hasHeader = hasHeader;
    io::DelimitedData data;
    const core::Status status = io::parseDelimited(text, format, data);
    REQUIRE(status.ok);
    return data.rows;
}

struct ImportFixture {
    core::DocumentModel model;
    core::DocumentChangeEventCollector events;
    core::EntityId sheetId;

    ImportFixture()
    {
        model.setEventSink(&events);
        model.resetToNew();
        events.clear();
        sheetId = model.sheets().front().id;
    }
};

} // namespace

TEST_CASE("parseDelimited reads plain delimited text", "[io][csv]")
{
    SECTION("comma separated")
    {
        const auto rows = parsed("a,b,c\nd,e,f\n");
        REQUIRE(rows.size() == 2);
        CHECK(rows[0] == std::vector<std::string>{"a", "b", "c"});
        CHECK(rows[1] == std::vector<std::string>{"d", "e", "f"});
    }
    SECTION("tab separated")
    {
        io::DelimitedFormat format;
        format.separator = '\t';
        io::DelimitedData data;
        REQUIRE(io::parseDelimited("one\ttwo\nthree\tfour", format, data).ok);
        CHECK(data.separator == '\t');
        REQUIRE(data.rows.size() == 2);
        CHECK(data.rows[1] == std::vector<std::string>{"three", "four"});
    }
    SECTION("semicolon and pipe files")
    {
        const auto semicolons = parsed("x;y;z\n", ';');
        REQUIRE(semicolons.size() == 1);
        CHECK(semicolons[0] == std::vector<std::string>{"x", "y", "z"});

        const auto pipes = parsed("x|y\n", '|');
        REQUIRE(pipes.size() == 1);
        CHECK(pipes[0] == std::vector<std::string>{"x", "y"});
    }
    SECTION("the used separator is reported")
    {
        io::DelimitedFormat format;
        format.separator = ';';
        io::DelimitedData data;
        REQUIRE(io::parseDelimited("a;b", format, data).ok);
        CHECK(data.separator == ';');
    }
}

TEST_CASE("separator auto-detection picks the most consistent candidate", "[io][csv]")
{
    SECTION("comma")
    {
        CHECK(parsed("a,b,c\n1,2,3\n").size() == 2);
        io::DelimitedData data;
        REQUIRE(io::parseDelimited("a,b,c\n1,2,3", io::DelimitedFormat{}, data).ok);
        CHECK(data.separator == ',');
    }
    SECTION("semicolon wins over commas inside values")
    {
        io::DelimitedData data;
        REQUIRE(io::parseDelimited("a;1,5;c\nx;2,5;y", io::DelimitedFormat{}, data).ok);
        CHECK(data.separator == ';');
    }
    SECTION("tab")
    {
        io::DelimitedData data;
        REQUIRE(io::parseDelimited("a\tb\nx\ty", io::DelimitedFormat{}, data).ok);
        CHECK(data.separator == '\t');
    }
    SECTION("pipe")
    {
        io::DelimitedData data;
        REQUIRE(io::parseDelimited("a|b|c\nx|y|z", io::DelimitedFormat{}, data).ok);
        CHECK(data.separator == '|');
    }
    SECTION("quoted semicolons and tabs do not score")
    {
        const std::string text = "name,note\n\"has ; semicolon\",2\n\"has \t tab\",3\n";
        io::DelimitedData data;
        REQUIRE(io::parseDelimited(text, io::DelimitedFormat{}, data).ok);
        CHECK(data.separator == ',');
        REQUIRE(data.rows.size() == 3);
        CHECK(data.rows[1][0] == "has ; semicolon");
        CHECK(data.rows[2][0] == "has \t tab");
    }
    SECTION("text without separators falls back to comma")
    {
        io::DelimitedData data;
        REQUIRE(io::parseDelimited("hello\nworld", io::DelimitedFormat{}, data).ok);
        CHECK(data.separator == ',');
        CHECK(data.rows.size() == 2);
    }
}

TEST_CASE("quoted fields follow RFC 4180", "[io][csv]")
{
    SECTION("embedded separators, doubled quotes and newlines")
    {
        const std::string text = "\"x,1\",\"he said \"\"hi\"\" ok\",\"multi\nline\"\nplain,last\n";
        const auto rows = parsed(text);
        REQUIRE(rows.size() == 2);
        CHECK(rows[0] == std::vector<std::string>{"x,1", "he said \"hi\" ok", "multi\nline"});
        CHECK(rows[1] == std::vector<std::string>{"plain", "last", ""});
    }
    SECTION("quotes inside an unquoted field stay literal")
    {
        const auto rows = parsed("ab\"cd\"ef\n");
        REQUIRE(rows.size() == 1);
        CHECK(rows[0] == std::vector<std::string>{"ab\"cd\"ef"});
    }
    SECTION("a quoted empty field survives")
    {
        const auto rows = parsed("\"\"\n");
        REQUIRE(rows.size() == 1);
        CHECK(rows[0] == std::vector<std::string>{""});
    }
}

TEST_CASE("parseDelimited handles BOM, line endings and blank lines", "[io][csv]")
{
    SECTION("UTF-8 BOM is stripped")
    {
        const auto rows = parsed("\xEF\xBB\xBF""a,b\n");
        REQUIRE(rows.size() == 1);
        CHECK(rows[0] == std::vector<std::string>{"a", "b"});
    }
    SECTION("line endings: LF, CRLF and CR")
    {
        CHECK(parsed("a,b\nc,d\n").size() == 2);
        CHECK(parsed("a,b\r\nc,d\r\n").size() == 2);
        CHECK(parsed("a,b\rc,d\r").size() == 2);
        const auto crlf = parsed("a,b\r\nc,d");
        CHECK(crlf[1] == std::vector<std::string>{"c", "d"});
    }
    SECTION("ragged rows are padded to the widest row")
    {
        const auto rows = parsed("a,b,c\nd\n");
        REQUIRE(rows.size() == 2);
        CHECK(rows[1] == std::vector<std::string>{"d", "", ""});
    }
    SECTION("empty lines in the middle are kept as empty rows")
    {
        const auto rows = parsed("a\n\n\nb");
        REQUIRE(rows.size() == 4);
        CHECK(rows[0] == std::vector<std::string>{"a"});
        CHECK(rows[1] == std::vector<std::string>{""});
        CHECK(rows[2] == std::vector<std::string>{""});
        CHECK(rows[3] == std::vector<std::string>{"b"});
    }
    SECTION("a completely empty last line is dropped")
    {
        CHECK(parsed("a,b\n").size() == 1);
        CHECK(parsed("a\n\n").size() == 1);
        CHECK(parsed("").empty());
        CHECK(parsed("\n").empty());
    }
    SECTION("an unterminated quote is an error with the line number")
    {
        io::DelimitedData data;
        const core::Status status = io::parseDelimited("a,b\n\"never closed", io::DelimitedFormat{}, data);
        CHECK_FALSE(status.ok);
        CHECK(data.rows.empty());
        CHECK(status.message.find('2') != std::string::npos);
    }
}

TEST_CASE("encodeDelimited quotes only when necessary and round-trips", "[io][csv]")
{
    SECTION("Excel-compatible quoting")
    {
        const std::string text = io::encodeDelimited({{"plain", "x"}, {"a,b", "say \"hi\"", "pad "}}, ',');
        CHECK(text == "plain,x\r\n\"a,b\",\"say \"\"hi\"\"\",\"pad \"");
    }
    SECTION("CRLF between rows, no trailing newline")
    {
        CHECK(io::encodeDelimited({{"a"}}, ',') == "a");
        CHECK(io::encodeDelimited({{"a"}, {"b"}}, ',') == "a\r\nb");
    }
    SECTION("round trip over tricky strings")
    {
        const std::vector<std::string> tricky = {
            "plain",
            "with,comma",
            "with;semicolon",
            "with\ttab",
            "with|pipe",
            "with \"quote\"",
            "with\nnewline",
            "with\r\ncrlf",
            " leading blank",
            "trailing blank ",
            "\xE4\xB8\xAD\xE6\x96\x87 text", // Chinese
            "\xF0\x9F\x98\x80", // emoji
            "",
            "2026-01-05",
            "line1\nline2",
        };
        for (const char separator : {',', ';', '\t', '|'}) {
            std::vector<std::vector<std::string>> rows;
            for (const auto& value : tricky) {
                rows.push_back({value, "tail-" + std::to_string(rows.size())});
            }
            const std::string encoded = io::encodeDelimited(rows, separator);
            io::DelimitedFormat format;
            format.separator = separator;
            io::DelimitedData data;
            REQUIRE(io::parseDelimited(encoded, format, data).ok);
            CHECK(data.rows == rows);
        }
        // A lone empty field needs explicit quotes to survive the round trip;
        // next to wider rows it is padded like any other short row.
        io::DelimitedData data;
        REQUIRE(io::parseDelimited(io::encodeDelimited({{""}}, ','), io::DelimitedFormat{}, data).ok);
        CHECK(data.rows == std::vector<std::vector<std::string>>{{""}});
        REQUIRE(io::parseDelimited(io::encodeDelimited({{"", "x"}, {""}}, ','), io::DelimitedFormat{}, data).ok);
        CHECK(data.rows == std::vector<std::vector<std::string>>{{"", "x"}, {"", ""}});
    }
    SECTION("empty input encodes to empty output")
    {
        CHECK(io::encodeDelimited({}, ',').empty());
    }
}

TEST_CASE("importDelimited creates a typed table with one header row", "[io][csv]")
{
    ImportFixture fixture;
    core::Table* table = nullptr;
    const std::string text = "name,amount,ok,day,code\nalice,42,true,2026-01-05,00123\n";
    REQUIRE(io::importDelimited(fixture.model, fixture.sheetId, text, io::DelimitedFormat{}, "Imported", table).ok);
    REQUIRE(table != nullptr);

    CHECK(table->name() == "Imported");
    CHECK(table->headerRows() == 1);
    REQUIRE(table->rowCount() == 2);
    REQUIRE(table->colCount() == 5);

    // The header line names the columns, one column per CSV field; there is
    // no header column: the first field is a column like the others.
    CHECK(table->valueAt(0, 0).text() == "name");
    CHECK(table->valueAt(0, 1).text() == "amount");
    CHECK(table->valueAt(1, 0).text() == "alice");

    const core::Cell* number = table->cell(table->rowIdAt(1), table->colIdAt(1));
    REQUIRE(number != nullptr);
    CHECK(number->value.type() == core::CellValueType::Number);
    CHECK(number->value.number() == 42.0);

    const core::Cell* flag = table->cell(table->rowIdAt(1), table->colIdAt(2));
    REQUIRE(flag != nullptr);
    CHECK(flag->value.type() == core::CellValueType::Boolean);
    CHECK(flag->value.boolean());

    const core::Cell* date = table->cell(table->rowIdAt(1), table->colIdAt(3));
    REQUIRE(date != nullptr);
    CHECK(date->value.type() == core::CellValueType::DateTime);

    const core::Cell* text1 = table->cell(table->rowIdAt(1), table->colIdAt(4));
    REQUIRE(text1 != nullptr);
    CHECK(text1->value.type() == core::CellValueType::String);
    CHECK(text1->value.text() == "00123"); // leading zeros stay text

    // Empty fields leave the cell store sparse.
    core::Table* sparse = nullptr;
    REQUIRE(io::importDelimited(fixture.model, fixture.sheetId, "a,,c\n1,,3\n", io::DelimitedFormat{}, "Sparse", sparse).ok);
    CHECK_FALSE(sparse->hasCell(1, 1));

    // The import was announced like ordinary edits.
    bool sawCells = false;
    bool sawObjectAdded = false;
    for (const auto& event : fixture.events.events) {
        sawCells = sawCells || event.kind == core::DocumentChangeEvent::Kind::CellsChanged;
        sawObjectAdded = sawObjectAdded || event.kind == core::DocumentChangeEvent::Kind::ObjectAdded;
    }
    CHECK(sawCells);
    CHECK(sawObjectAdded);
}

TEST_CASE("importDelimited names, placement and column widths follow the rules", "[io][csv]")
{
    ImportFixture fixture;

    SECTION("names are made unique per sheet")
    {
        core::Table* first = nullptr;
        core::Table* second = nullptr;
        REQUIRE(io::importDelimited(fixture.model, fixture.sheetId, "a\n1\n", io::DelimitedFormat{}, "Data", first).ok);
        REQUIRE(io::importDelimited(fixture.model, fixture.sheetId, "a\n2\n", io::DelimitedFormat{}, "Data", second).ok);
        CHECK(first->name() == "Data");
        CHECK(second->name() == "Data 2");
    }
    SECTION("the table lands below every existing object")
    {
        // The starter table of a new document ends at y = 110 + 6 * 26.
        double lowest = 0.0;
        for (const auto& object : fixture.model.sheetById(fixture.sheetId)->objects) {
            lowest = std::max(lowest, object->bounds().bottom());
        }
        auto& note = fixture.model.addObject(std::make_unique<core::TextBox>(core::kInvalidId, fixture.sheetId, "note"));
        note.setBounds(core::Rect{0.0, lowest + 500.0, 300.0, 100.0});

        core::Table* imported = nullptr;
        REQUIRE(io::importDelimited(fixture.model, fixture.sheetId, "a\n1\n", io::DelimitedFormat{}, "T", imported).ok);
        CHECK(imported->x() == 120.0);
        CHECK(imported->y() == Catch::Approx(note.bounds().bottom() + 72.0));
    }
    SECTION("column widths fit the content and stay clamped")
    {
        const std::string longText(120, 'w'); // far beyond the 360 px cap
        const std::string text = "n," + longText + ",中文列\n1,x,y\n";
        core::Table* imported = nullptr;
        REQUIRE(io::importDelimited(fixture.model, fixture.sheetId, text, io::DelimitedFormat{}, "Widths", imported).ok);
        REQUIRE(imported->colCount() == 3);
        for (int c = 0; c < 3; ++c) {
            CHECK(imported->cols[static_cast<std::size_t>(c)].width >= 60.0);
            CHECK(imported->cols[static_cast<std::size_t>(c)].width <= 360.0);
        }
        CHECK(imported->cols[0].width == Catch::Approx(60.0)); // "n"/"1" hit the lower clamp
        CHECK(imported->cols[1].width == Catch::Approx(360.0)); // long text hits the upper clamp
        CHECK(imported->cols[2].width > 60.0); // CJK glyphs are measured wider
        // Body rows keep the table default height.
        CHECK(imported->rows[1].height == Catch::Approx(imported->options.defaultRowHeight));
    }
}

TEST_CASE("percent input receives the default percent format", "[io][csv]")
{
    ImportFixture fixture;
    core::Table* table = nullptr;
    const io::DelimitedFormat noHeader{.separator = 0, .hasHeader = false};
    REQUIRE(io::importDelimited(fixture.model, fixture.sheetId, "12.5%\n7,0\n", noHeader, "Rates", table).ok);
    // hasHeader == false: every line is data, under an empty header row.
    CHECK(table->headerRows() == 1);
    REQUIRE(table->rowCount() == 3);
    REQUIRE(table->colCount() == 2);
    CHECK(table->valueAt(0, 0).isEmpty());

    const core::Cell* percent = table->cell(table->rowIdAt(1), table->colIdAt(0));
    REQUIRE(percent != nullptr);
    CHECK(percent->value.type() == core::CellValueType::Number);
    CHECK(percent->value.number() == Catch::Approx(0.125));
    REQUIRE(percent->formatId != 0);
    const core::CellFormat* format = fixture.model.formats().find(percent->formatId);
    REQUIRE(format != nullptr);
    CHECK(format->kind == core::FormatKind::Percent);

    // Neighbouring plain numbers are not affected.
    const core::Cell* plain = table->cell(table->rowIdAt(2), table->colIdAt(0));
    REQUIRE(plain != nullptr);
    CHECK(plain->formatId == 0);
}

TEST_CASE("hasHeader == false imports under an empty header row", "[io][csv]")
{
    ImportFixture fixture;
    core::Table* table = nullptr;
    io::DelimitedFormat format;
    format.hasHeader = false;
    REQUIRE(io::importDelimited(fixture.model, fixture.sheetId, "a,b\n1,2\n", format, "Raw", table).ok);
    CHECK(table->headerRows() == 1);
    REQUIRE(table->rowCount() == 3);
    CHECK(table->columnTitle(0) == ""); // the titles are the user's to fill in
    CHECK(table->valueAt(1, 0).text() == "a");
    CHECK(table->valueAt(2, 1).number() == 2.0);
    CHECK(table->bodyRowCount() == 2);
}

TEST_CASE("importDelimited reports parse errors", "[io][csv]")
{
    ImportFixture fixture;
    core::Table* table = nullptr;
    const core::Status status = io::importDelimited(
        fixture.model, fixture.sheetId, "a\n\"broken", io::DelimitedFormat{}, "Broken", table);
    CHECK_FALSE(status.ok);
    CHECK(table == nullptr);
    CHECK_FALSE(status.message.empty());
}

TEST_CASE("exportDelimited writes visible cells only", "[io][csv]")
{
    ImportFixture fixture;
    const core::EntityId tableId = fixture.model.addTable(fixture.sheetId, "Grid", 0.0, 0.0, 3, 3).id();
    core::Table& table = *fixture.model.tableById(tableId);

    fixture.model.cellAtPos(tableId, 0, 1).value = core::CellValue::text("b");
    fixture.model.cellAtPos(tableId, 1, 0).value = core::CellValue::text("r1");
    core::Cell& percent = fixture.model.cellAtPos(tableId, 1, 1);
    percent.value = core::CellValue::number(0.125);
    const std::int32_t percentFormat = fixture.model.internFormat(core::CellFormat::defaultsFor(core::FormatKind::Percent));
    fixture.model.setCellFormat(tableId, table.rowIdAt(1), table.colIdAt(1), percentFormat);
    fixture.model.cellAtPos(tableId, 2, 1).value = core::CellValue::text("a,b");
    fixture.model.cellAtPos(tableId, 2, 2).value = core::CellValue::boolean(true);

    SECTION("raw values")
    {
        // Each row has three columns, so every line ends with a separator.
        CHECK(io::exportDelimited(table, ',', false) == ",b,\r\nr1,0.125,\r\n,\"a,b\",true");
    }
    SECTION("formatted values use the pooled cell format")
    {
        const std::string withPool = io::exportDelimited(table, ',', true, &fixture.model.formats());
        CHECK(withPool == ",b,\r\nr1,12.5%,\r\n,\"a,b\",true");
        // Without a pool the percent format is unknown and the automatic
        // rendering is used.
        const std::string withoutPool = io::exportDelimited(table, ',', true);
        CHECK(withoutPool == ",b,\r\nr1,0.125,\r\n,\"a,b\",true");
    }
    SECTION("hidden rows and columns are skipped")
    {
        fixture.model.setRowHidden(tableId, 1, true);
        fixture.model.setColumnHidden(tableId, 1, true);
        CHECK(io::exportDelimited(table, ';', false) == ";\r\n;true");
    }
    SECTION("custom separators are honoured")
    {
        // The comma inside "a,b" only needs quoting under a comma separator.
        CHECK(io::exportDelimited(table, '\t', false) == "\tb\t\r\nr1\t0.125\t\r\n\ta,b\ttrue");
    }
}
