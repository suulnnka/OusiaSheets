#include <catch2/catch_all.hpp>

#include "core/layout/Autofill.h"
#include "core/util/Clock.h"
#include "core/layout/MergedRangeIndex.h"
#include "core/layout/SmartGuideSolver.h"
#include "core/layout/TableAxisMetrics.h"
#include "core/model/Document.h"
#include "core/value/InputParser.h"
#include "core/value/ValueFormatter.h"

using namespace ousia::core;

TEST_CASE("Axis metrics map offsets to indexes with hidden entries", "[core][layout]")
{
    TableAxisMetrics axis;
    CHECK(axis.isEmpty());
    CHECK(axis.count() == 0);

    std::vector<AxisEntry> entries;
    for (int i = 0; i < 4; ++i) {
        AxisEntry entry;
        entry.id = static_cast<EntityId>(i + 1);
        entry.size = 10.0;
        entries.push_back(entry);
    }
    entries[1].hidden = true;
    axis.build(entries);

    CHECK(axis.count() == 4);
    CHECK(axis.total() == Catch::Approx(30.0));
    CHECK(axis.start(0) == 0.0);
    CHECK(axis.end(0) == Catch::Approx(10.0));
    CHECK(axis.start(1) == Catch::Approx(10.0));
    CHECK(axis.end(1) == Catch::Approx(10.0));
    CHECK(axis.start(2) == Catch::Approx(10.0));
    CHECK(axis.end(3) == Catch::Approx(30.0));
    CHECK(axis.isHidden(1));
    CHECK(axis.id(2) == 3);

    CHECK(axis.indexAt(0.0) == 0);
    CHECK(axis.indexAt(9.99) == 0);
    CHECK(axis.indexAt(10.0) == 2); // skips the hidden entry
    CHECK(axis.indexAt(29.99) == 3);
    CHECK(axis.indexAt(-1.0) == -1);
    CHECK(axis.indexAt(30.0) == -1);

    CHECK(axis.lowerBound(-5.0) == 0);
    CHECK(axis.lowerBound(0.0) == 0);
    CHECK(axis.lowerBound(10.0) == 2);
    CHECK(axis.lowerBound(25.0) == 3);
    CHECK(axis.lowerBound(100.0) == 4);

    int first = -2;
    int last = -2;
    axis.rangeFor(10.0, 20.0, &first, &last);
    CHECK(first == 2);
    CHECK(last == 2);
    axis.rangeFor(0.0, 30.0, &first, &last);
    CHECK(first == 0);
    CHECK(last == 3);
    axis.rangeFor(40.0, 60.0, &first, &last);
    CHECK(first > last); // empty

    CHECK(axis.resizableIndexBefore(3) == 2);
    CHECK(axis.resizableIndexBefore(2) == 0); // entry 1 is hidden
    CHECK(axis.resizableIndexBefore(0) == -1);

    axis.buildUniform(3, 26.0);
    CHECK(axis.count() == 3);
    CHECK(axis.total() == Catch::Approx(78.0));
}

TEST_CASE("Merged range index finds blocks by position", "[core][layout]")
{
    DocumentModel model;
    model.resetToNew();
    Table& table = model.addTable(model.sheets().front().id, "t", 0.0, 0.0, 6, 4);
    REQUIRE(model.mergeCells(table.id(), 1, 1, 2, 2));
    REQUIRE(model.mergeCells(table.id(), 3, 1, 3, 2));

    MergedRangeIndex index;
    index.rebuild(table);
    REQUIRE(index.blocks().size() == 2);
    CHECK(index.anchorAt(1, 1) != nullptr);
    CHECK(index.anchorAt(2, 2) == nullptr);
    const MergedBlock* block = index.blockAt(2, 2);
    REQUIRE(block != nullptr);
    CHECK(block->row == 1);
    CHECK(block->col == 1);
    CHECK(block->rowSpan == 2);
    CHECK(block->colSpan == 2);
    CHECK(index.isMerged(3, 1));
    CHECK_FALSE(index.isMerged(0, 0));
    CHECK_FALSE(index.isMerged(2, 3));

    // Deleting a row leaves stale ids behind: the index simply drops them.
    model.removeRows(table.id(), 3, 1);
    index.rebuild(table);
    CHECK(index.blocks().size() == 1);
}

TEST_CASE("Smart guides snap the nearest marker within tolerance", "[core][layout]")
{
    const std::vector<Rect> others{{100.0, 100.0, 200.0, 50.0}, {500.0, 420.0, 100.0, 100.0}};

    auto result = SmartGuideSolver::solve(Rect{103.0, 250.0, 80.0, 40.0}, others, 5.0);
    CHECK(result.snappedX);
    CHECK_FALSE(result.snappedY);
    CHECK(result.dx == Catch::Approx(-3.0));
    CHECK(result.dy == Catch::Approx(0.0));
    REQUIRE(result.verticalGuides.size() == 1);
    CHECK(result.verticalGuides.front() == Catch::Approx(100.0));

    // Centre of the moving object snaps to the centre of a stationary one.
    result = SmartGuideSolver::solve(Rect{497.0, 300.0, 100.0, 20.0}, others, 6.0);
    CHECK(result.snappedX);
    CHECK(result.dx == Catch::Approx(3.0));

    result = SmartGuideSolver::solve(Rect{800.0, 800.0, 50.0, 50.0}, others, 5.0);
    CHECK_FALSE(result.snappedX);
    CHECK_FALSE(result.snappedY);
    CHECK(result.verticalGuides.empty());

    CHECK(SmartGuideSolver::equalSpacingGap(Rect{0, 0, 100, 10}, Rect{110, 0, 100, 10}, Rect{220, 0, 100, 10}, 1.0) == Catch::Approx(10.0));
    CHECK(SmartGuideSolver::equalSpacingGap(Rect{0, 0, 100, 10}, Rect{130, 0, 100, 10}, Rect{220, 0, 100, 10}, 1.0) < 0.0);
}

TEST_CASE("Autofill continues numbers, dates and labelled counters", "[core][autofill]")
{
    const auto numbers = extrapolateValues({CellValue::number(1), CellValue::number(2)}, 3);
    REQUIRE(numbers.size() == 3);
    CHECK(numbers == std::vector<CellValue>{CellValue::number(3), CellValue::number(4), CellValue::number(5)});

    CHECK(extrapolateValues({CellValue::number(7)}, 2) == std::vector<CellValue>{CellValue::number(7), CellValue::number(7)});
    CHECK(extrapolateValues({CellValue::number(10), CellValue::number(8)}, 2) == std::vector<CellValue>{CellValue::number(6), CellValue::number(4)});
    CHECK(extrapolateValues({CellValue::number(0.1), CellValue::number(0.2)}, 1).front().number() == Catch::Approx(0.3));

    // Irregular numbers repeat the pattern.
    CHECK(extrapolateValues({CellValue::number(1), CellValue::number(5), CellValue::number(9), CellValue::number(2)}, 2)
        == std::vector<CellValue>{CellValue::number(1), CellValue::number(5)});

    // Dates step by whole months when the seeds share a day.
    // Dates are built in UTC so the expectations do not depend on the machine timezone.
    const FormatContext utc{0, "CNY"};
    const auto utcDate = [](int month, int day) {
        return CellValue::dateTime(unixMsFromCivil(CivilTime{2026, month, day}, 0));
    };
    const auto dates = extrapolateValues({utcDate(1, 15), utcDate(2, 15)}, 3);
    REQUIRE(dates.size() == 3);
    CHECK(ValueFormatter::text(dates[0], CellFormat{}, utc) == "2026-03-15");
    CHECK(ValueFormatter::text(dates[2], CellFormat{}, utc) == "2026-05-15");

    const auto days = extrapolateValues({utcDate(1, 1), utcDate(1, 4)}, 1);
    CHECK(ValueFormatter::text(days.front(), CellFormat{}, utc) == "2026-01-07");

    // Text with an embedded counter keeps padding and wording.
    const auto items = extrapolateValues({CellValue::text("Item3")}, 2);
    CHECK(items == std::vector<CellValue>{CellValue::text("Item4"), CellValue::text("Item5")});
    CHECK(extrapolateValues({CellValue::text("第007号")}, 2) == std::vector<CellValue>{CellValue::text("第008号"), CellValue::text("第009号")});
    CHECK(extrapolateValues({CellValue::text("Item3"), CellValue::text("Item5")}, 2) == std::vector<CellValue>{CellValue::text("Item7"), CellValue::text("Item9")});
    // A non-arithmetic counter repeats the pattern.
    CHECK(extrapolateValues({CellValue::text("Item1"), CellValue::text("Item2"), CellValue::text("Item4")}, 2) == std::vector<CellValue>{CellValue::text("Item1"), CellValue::text("Item2")});
    CHECK(extrapolateValues({CellValue::text("1月"), CellValue::text("2月")}, 2) == std::vector<CellValue>{CellValue::text("3月"), CellValue::text("4月")});

    // Named lists cycle.
    CHECK(extrapolateValues({CellValue::text("Jan"), CellValue::text("Feb")}, 2) == std::vector<CellValue>{CellValue::text("Mar"), CellValue::text("Apr")});
    CHECK(extrapolateValues({CellValue::text("November")}, 2) == std::vector<CellValue>{CellValue::text("December"), CellValue::text("January")});
    CHECK(extrapolateValues({CellValue::text("\xE6\x98\x9F\xE6\x9C\x9F\xE4\xBA\x94")}, 2) == std::vector<CellValue>{CellValue::text("\xE6\x98\x9F\xE6\x9C\x9F\xE5\x85\xAD"), CellValue::text("\xE6\x98\x9F\xE6\x9C\x9F\xE6\x97\xA5")});
    CHECK(extrapolateValues({CellValue::text("Q3")}, 2) == std::vector<CellValue>{CellValue::text("Q4"), CellValue::text("Q1")});

    // Everything else is copied or repeated.
    CHECK(extrapolateValues({CellValue::text("pending")}, 2) == std::vector<CellValue>{CellValue::text("pending"), CellValue::text("pending")});
    CHECK(extrapolateValues({CellValue::boolean(true), CellValue::boolean(false)}, 1) == std::vector<CellValue>{CellValue::boolean(true)});
    CHECK(extrapolateValues({}, 3).empty());
}
