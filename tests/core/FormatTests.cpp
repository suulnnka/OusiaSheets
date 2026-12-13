#include <catch2/catch_all.hpp>

#include "core/model/Document.h"
#include "core/model/StylePool.h"
#include "core/types/CellFormat.h"
#include "core/types/ErrorCode.h"
#include "core/util/Clock.h"
#include "core/value/InputParser.h"
#include "core/value/ValueFormatter.h"

using namespace ousia::core;

TEST_CASE("Cell values compare exactly and carry errors", "[core][value]")
{
    CHECK(CellValue::number(1.5) == CellValue::number(1.5));
    CHECK_FALSE(CellValue::number(1) == CellValue::text("1"));
    CHECK_FALSE(CellValue{} == CellValue::text("")); // empty is not an empty string
    CHECK(CellValue::boolean(true).numeric() == 1.0);
    CHECK_FALSE(CellValue::text("5").isNumeric());
    CHECK(CellValue::dateTime(1000).numeric() == 1000.0);
    CHECK(CellValue::number(-12.25).toPlainString() == "-12.25");
    CHECK(CellValue::boolean(false).toPlainString() == "false");

    const CellValue error = CellValue::error(ErrorCode::Ref, "行已删除");
    CHECK(error.isError());
    CHECK(error.errorCode() == ErrorCode::Ref);
    CHECK(error.errorMessage() == "行已删除");
    CHECK(error.toPlainString() == "#REF!");
    CHECK_FALSE(error == CellValue::error(ErrorCode::Ref));
    CHECK(errorLabel(ErrorCode::SqlCycle) == "#SQL_CYCLE!");
    CHECK(formatError(ErrorCode::Cycle) == "#CYCLE!");
    CHECK(formatError(ErrorCode::Value, "x") == "#VALUE!: x");
    CHECK(errorCodeFromLabel("#DIV/0!") == ErrorCode::DivByZero);
    CHECK(errorCodeFromLabel("#NOPE!") == ErrorCode::None);
    CHECK(errorCodeFromLabel("#VALUE!: detail") == ErrorCode::None);

    // A cell holds a value, and a style and a format: a formula is a property
    // of its column (doc 04 section 2.1), never of a cell.
    Cell cell;
    CHECK(cell.isBlank());
    CHECK(cell.value.isEmpty());
    cell.value = CellValue::text("x");
    CHECK_FALSE(cell.isBlank());
    cell.value = CellValue{}; // back to empty
    CHECK(cell.isBlank());
    cell.value = CellValue::error(ErrorCode::None); // type Error with code 0
    CHECK(cell.value.type() == CellValueType::Error);
    CHECK_FALSE(cell.isBlank());
    cell.value = CellValue{};
    cell.styleId = 3;
    CHECK_FALSE(cell.isBlank()); // a style alone keeps the cell
    cell.styleId = 0;
    cell.formatId = 2;
    CHECK_FALSE(cell.isBlank());
    cell.formatId = 0;
    cell.controlJson = "{}";
    CHECK_FALSE(cell.isBlank());
    cell.controlJson.clear();
    CHECK(cell.isBlank());
    CHECK(cell == Cell{});
}

TEST_CASE("Input parsing follows the automatic rules", "[core][input]")
{
    const CellFormat automatic;

    CHECK(parseCellInput("123", automatic).value.type() == CellValueType::Number);
    CHECK(parseCellInput(" 1,234.5 ", automatic).value.number() == 1234.5);
    CHECK(parseCellInput("-3e2", automatic).value.number() == -300.0);
    CHECK(parseCellInput("hello", automatic).value.text() == "hello");
    CHECK(parseCellInput("  spaced  ", automatic).value.text() == "  spaced  "); // text keeps its blanks
    CHECK(parseCellInput("   ", automatic).value.isEmpty());
    CHECK(parseCellInput("TRUE", automatic).value.boolean());
    CHECK(parseCellInput("false", automatic).value.type() == CellValueType::Boolean);

    // Percent input is scaled and flagged so the caller can apply the format.
    const ParsedInput percent = parseCellInput("12.5%", automatic);
    CHECK(percent.value.number() == Catch::Approx(0.125));
    CHECK(percent.percentInput);

    // Dates in the local timezone round-trip through the formatter.
    const ParsedInput date = parseCellInput("2026/1/5", automatic);
    CHECK(date.value.type() == CellValueType::DateTime);
    CHECK(date.dateTimeInput);
    const FormatContext local{localUtcOffsetMinutes(static_cast<std::int64_t>(date.value.number()))};
    CHECK(ValueFormatter::text(date.value, automatic, local) == "2026-01-05");
    CHECK(ValueFormatter::text(parseCellInput("2026-01-05 09:30:00", automatic).value, automatic, local) == "2026-01-05 09:30:00");

    // Invalid dates stay text.
    CHECK(parseCellInput("2026-02-30", automatic).value.type() == CellValueType::String);
    CHECK(parseCellInput("2026-13-01", automatic).value.type() == CellValueType::String);
    CHECK(parseCellInput("1/5", automatic).value.type() == CellValueType::String);
}

TEST_CASE("Input parsing respects the cell format", "[core][input]")
{
    CHECK(parseCellInput("00123", CellFormat::of(FormatKind::Text)).value.text() == "00123");
    CHECK(parseCellInput("12", CellFormat::of(FormatKind::Percent)).value.number() == Catch::Approx(0.12));
    CHECK(parseCellInput("$1,200.50", CellFormat::defaultsFor(FormatKind::Currency)).value.number() == 1200.5);
    CHECK(parseCellInput("abc", CellFormat::of(FormatKind::Number)).value.type() == CellValueType::String);

    const CellFormat checkbox = CellFormat::of(FormatKind::Checkbox);
    CHECK(parseCellInput("yes", checkbox).value.boolean());
    CHECK(parseCellInput("否", checkbox).value.boolean() == false);
    CHECK(parseCellInput("maybe", checkbox).value.type() == CellValueType::String);

    const CellFormat duration = CellFormat::of(FormatKind::Duration);
    CHECK(parseCellInput("2h 30m", duration).value.number() == Catch::Approx(9000000.0));
    CHECK(parseCellInput("1d 4h", duration).value.number() == Catch::Approx(100800000.0));
    CHECK(parseCellInput("90m", duration).value.number() == Catch::Approx(5400000.0));
    CHECK(parseCellInput("1:30", duration).value.number() == Catch::Approx(5400000.0));
    CHECK(parseCellInput("0:01:30.250", duration).value.number() == Catch::Approx(90250.0));
    CHECK(parseCellInput("1天2小时", duration).value.number() == Catch::Approx(93600000.0));
    CHECK(parseCellInput("later", duration).value.type() == CellValueType::String);
    CHECK(parseCellInput("2h 30m 1x", duration).value.type() == CellValueType::String);

    CHECK(formulaSourceOf("= A1 + 1").value() == "A1 + 1");
    CHECK_FALSE(formulaSourceOf("A1 + 1").has_value());
    CHECK_FALSE(formulaSourceOf("=").has_value());
}

TEST_CASE("Value formatter renders every format kind", "[core][format]")
{
    const FormatContext utc{0, "CNY"};

    CHECK(ValueFormatter::text(CellValue::number(1200), CellFormat{}, utc) == "1200");
    CHECK(ValueFormatter::text(CellValue::number(0.1 + 0.2), CellFormat{}, utc) == "0.3");
    CHECK(ValueFormatter::text(CellValue::number(12.5), CellFormat{}, utc) == "12.5");
    CHECK(ValueFormatter::text(CellValue::number(1e21), CellFormat{}, utc) == "1e+21");
    CHECK(ValueFormatter::text(CellValue::text("x"), CellFormat{}, utc) == "x");
    CHECK(ValueFormatter::text(CellValue::error(ErrorCode::DivByZero), CellFormat{}, utc) == "#DIV/0!");
    CHECK(ValueFormatter::text(CellValue{}, CellFormat{}, utc).empty());

    FormatOptions twoDigits;
    twoDigits.decimals = 2;
    CHECK(ValueFormatter::text(CellValue::number(-1234567.891), CellFormat::of(FormatKind::Number, twoDigits), utc) == "-1,234,567.89");
    CHECK(ValueFormatter::text(CellValue::number(1234.5), CellFormat::defaultsFor(FormatKind::Currency), utc) == "\xC2\xA5" "1,234.50");
    FormatOptions usd;
    usd.decimals = 2;
    usd.currencyCode = "USD";
    CHECK(ValueFormatter::text(CellValue::number(1234.5), CellFormat::of(FormatKind::Currency, usd), utc) == "$1,234.50");
    // A currency format without its own code falls back to the context.
    FormatOptions codeless;
    codeless.decimals = 2;
    codeless.currencyCode = "";
    CHECK(ValueFormatter::text(CellValue::number(9), CellFormat::of(FormatKind::Currency, codeless), FormatContext{0, "EUR"}) == "\xE2\x82\xAC" "9.00");

    FormatOptions parens = twoDigits;
    parens.negativeInParens = true;
    CHECK(ValueFormatter::text(CellValue::number(-5), CellFormat::of(FormatKind::Number, parens), utc) == "(5.00)");

    CHECK(ValueFormatter::text(CellValue::number(0.125), CellFormat::defaultsFor(FormatKind::Percent), utc) == "12.5%");
    CHECK(ValueFormatter::text(CellValue::number(1), CellFormat::defaultsFor(FormatKind::Percent), utc) == "100.0%");

    const CellValue instant = CellValue::dateTime(unixMsFromCivil(CivilTime{2026, 3, 8, 21, 5, 7}, 0));
    FormatOptions date;
    date.datePattern = "yyyy年M月d日";
    date.timePattern = "HH:mm";
    CHECK(ValueFormatter::text(instant, CellFormat::of(FormatKind::DateTime, date), FormatContext{0, "CNY"}) == "2026年3月8日 21:05");

    CHECK(ValueFormatter::duration(9000000.0) == "2h 30m");
    CHECK(ValueFormatter::duration(100800000.0) == "1d 4h");
    CHECK(ValueFormatter::duration(45000.0) == "45s");
    CHECK(ValueFormatter::duration(90250.0) == "1m 30.250s");
    CHECK(ValueFormatter::duration(0.0) == "0s");
    CHECK(ValueFormatter::duration(-3600000.0) == "-1h");
    CHECK(ValueFormatter::text(CellValue::durationMs(7200000.0), CellFormat{}, utc) == "2h");

    CHECK(ValueFormatter::alignRight(CellValue::number(1), CellFormat{}));
    CHECK_FALSE(ValueFormatter::alignRight(CellValue::text("1"), CellFormat{}));
    CHECK_FALSE(ValueFormatter::alignRight(CellValue::number(1), CellFormat::of(FormatKind::Checkbox)));
    CHECK(ValueFormatter::alignCenter(CellValue::boolean(true), CellFormat{}));
    CHECK(ValueFormatter::alignCenter(CellValue::number(3), CellFormat::of(FormatKind::StarRating)));
}

TEST_CASE("Formats and styles serialise canonically and deduplicate", "[core][format]")
{
    const CellFormat currency = CellFormat::defaultsFor(FormatKind::Currency);
    auto json = cellFormatToJson(currency);
    CHECK(json["kind"].toString() == "currency");
    CHECK(json["decimals"].toInt() == 2);
    CHECK(cellFormatFromJson(json) == currency);

    // Only non-default options are written.
    Json options = formatOptionsToJson(FormatOptions{});
    CHECK(options.empty());

    FormatOptions popup;
    popup.popupOptions = {"待办", "进行中", "完成"};
    const CellFormat popupFormat = CellFormat::of(FormatKind::Popup, popup);
    REQUIRE(cellFormatFromJson(cellFormatToJson(popupFormat)) == popupFormat);
    CHECK(cellFormatToJson(popupFormat).dump() == R"({"kind":"popup","popupOptions":["待办","进行中","完成"]})");

    FormatPool pool;
    const std::int32_t first = pool.intern(currency);
    CHECK(pool.intern(CellFormat::defaultsFor(FormatKind::Currency)) == first);
    CHECK(pool.intern(CellFormat{}) != first);
    CHECK(pool.lookup(currency) == first);
    CHECK(pool.get(first, CellFormat{}) == currency);
    CHECK(pool.get(999, CellFormat{}) == CellFormat{});
    // Loaded ids are preserved so that pool ids equal database ids.
    const std::int32_t loaded = pool.internWithId(40, CellFormat::of(FormatKind::Text));
    CHECK(loaded == 40);
    CHECK(pool.find(40) != nullptr);
    CHECK(pool.internWithId(77, CellFormat::of(FormatKind::Text)) == 40);

    CellStyle style;
    style.bold = true;
    style.textColor = "#FF0000";
    style.bottom = BorderLine{"#000000", 1.5};
    style.hAlign = HAlign::Right;
    const Json styleJson = cellStyleToJson(style);
    CHECK(styleJson.dump() == R"({"bold":true,"borders":{"bottom":{"color":"#000000","width":1.5}},"hAlign":"right","textColor":"#FF0000"})");
    CHECK(cellStyleFromJson(styleJson) == style);
    CHECK(cellStyleToJson(CellStyle{}).empty());

    const TableTheme theme = tableThemeFromJson(tableThemeToJson(TableTheme{}));
    CHECK(theme == TableTheme{});
    CHECK_FALSE(tableStylePresets().empty());
}

TEST_CASE("Document pools emit events only for new records", "[core][format]")
{
    DocumentModel model;
    model.resetToNew();
    DocumentChangeEventCollector events;
    model.setEventSink(&events);

    const std::int32_t id = model.internStyle(CellStyle{}); // "inherit everything" is a valid record
    CHECK(model.internStyle(CellStyle{}) == id);
    REQUIRE(events.events.size() == 1);
    CHECK(events.events.front().kind == DocumentChangeEvent::Kind::StylesChanged);
    CHECK(events.events.front().poolIds == std::vector<std::int32_t>{id});

    const std::int32_t formatId = model.internFormat(CellFormat::of(FormatKind::Checkbox));
    CHECK(formatId >= 1);
    CHECK(events.events.back().kind == DocumentChangeEvent::Kind::FormatsChanged);
}
