#include "io/TableImport.h"

#include "core/types/CellFormat.h"
#include "core/types/CellValue.h"
#include "core/util/Text.h"
#include "core/value/InputParser.h"

#include <algorithm>
#include <cstdint>

namespace ousia::io {
namespace {

// Import placement: a fixed left margin, stacked below everything already on
// the sheet, with the same top margin an empty sheet uses for its first table.
constexpr double kImportX = 120.0;
constexpr double kFirstTableY = 110.0;
// A card shows its name above its cells (36 px) and has a margin: the gap
// clears both with room to spare.
constexpr double kImportGap = 72.0;

// Column width fitting (PRD section 7.4): content width plus padding, clamped.
constexpr double kMinColumnWidth = 60.0;
constexpr double kMaxColumnWidth = 360.0;
constexpr double kColumnPadding = 24.0;

// Structural limits mirror DocumentModel::addTable so that both paths produce
// tables the rest of the application can handle.
constexpr int kMaxImportRows = 1000000;
constexpr int kMaxImportCols = 16384;

// Digit strings with a leading zero are codes (postal codes, part numbers),
// not numbers: imports keep them as text instead of losing the zeros.
bool looksLikeLeadingZeroCode(const std::string_view text)
{
    const std::string_view trimmed = core::trim(text);
    if (trimmed.size() < 2 || trimmed.front() != '0') {
        return false;
    }
    return std::all_of(trimmed.begin(), trimmed.end(), [](const char c) { return c >= '0' && c <= '9'; });
}

} // namespace

double estimatedTextWidth(std::string_view text)
{
    // 12 pt rendering: ASCII glyphs around 7 px, everything from the Hangul
    // Jamo block upwards (CJK, full-width forms, emoji) around 13 px.
    double width = 0.0;
    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::uint32_t codePoint = core::decodeUtf8(text, pos);
        width += codePoint >= 0x1100 ? 13.0 : 7.0;
    }
    return width;
}

core::Status attachImportedTable(core::DocumentModel& model, core::EntityId sheetId, const std::string& name,
    bool hasHeader, std::vector<std::vector<ImportedCell>> cells, core::Table*& outTable)
{
    outTable = nullptr;
    core::Sheet* sheet = model.sheetById(sheetId);
    if (sheet == nullptr) {
        return core::Status::failure("import", "no such sheet");
    }

    // Without a header line every imported row is data: an empty header row
    // goes on top of them.
    if (!hasHeader) {
        cells.insert(cells.begin(), std::vector<ImportedCell>{});
    }

    // Pad every row to the widest row and keep at least a 1x1 table so that a
    // degenerate import still yields a usable canvas object.
    std::size_t colCount = 1;
    for (const auto& row : cells) {
        colCount = std::max(colCount, row.size());
    }
    colCount = std::min(colCount, static_cast<std::size_t>(kMaxImportCols));
    if (cells.empty()) {
        cells.emplace_back();
    }
    cells.resize(std::min(cells.size(), static_cast<std::size_t>(kMaxImportRows)));
    for (auto& row : cells) {
        row.resize(colCount);
    }
    const int rowCount = static_cast<int>(cells.size());
    const int colCountInt = static_cast<int>(colCount);

    double y = kFirstTableY;
    for (const auto& object : sheet->objects) {
        y = std::max(y, object->bounds().bottom() + kImportGap);
    }

    // Row 0 is the header row, as in every table.
    auto table = std::make_unique<core::Table>(core::kInvalidId, sheetId, name);
    table->setBounds(core::Rect{kImportX, y, 0.0, 0.0});

    for (int c = 0; c < colCountInt; ++c) {
        double widest = 0.0;
        for (const auto& row : cells) {
            widest = std::max(widest, estimatedTextWidth(row[static_cast<std::size_t>(c)].text));
        }
        const double width = std::clamp(widest + kColumnPadding, kMinColumnWidth, kMaxColumnWidth);
        table->appendColumn(model.allocId(), static_cast<std::int64_t>(c) * core::Table::kOrderKeyStep, width);
    }
    for (int r = 0; r < rowCount; ++r) {
        table->appendRow(model.allocId(), static_cast<std::int64_t>(r) * core::Table::kOrderKeyStep,
            table->options.defaultRowHeight);
    }

    core::Table& attached = model.addObject(std::move(table));

    // Cells go through the recorded API so that the rest of the application
    // sees the import as ordinary edits. The header row is the column titles:
    // its cells are text, however they read.
    for (int r = 0; r < rowCount; ++r) {
        for (int c = 0; c < colCountInt; ++c) {
            const ImportedCell& imported = cells[static_cast<std::size_t>(r)][static_cast<std::size_t>(c)];
            if (imported.text.empty()) {
                continue; // the cell store stays sparse
            }
            core::CellValue value;
            bool percent = false;
            if (r == core::Table::kHeaderRow) {
                value = core::CellValue::text(imported.text);
            } else if (imported.asJson) {
                value = core::CellValue::json(imported.text);
            } else if (looksLikeLeadingZeroCode(imported.text)) {
                value = core::CellValue::text(imported.text);
            } else {
                const core::ParsedInput parsed = core::parseCellInput(imported.text, core::CellFormat{});
                percent = parsed.percentInput;
                // A cell that fails to interpret keeps its source text.
                value = parsed.value.isError() ? core::CellValue::text(imported.text) : parsed.value;
            }
            if (value.isEmpty()) {
                continue;
            }
            model.cellAtPos(attached.id(), r, c).value = value;
            if (percent) {
                const std::int32_t formatId = model.internFormat(core::CellFormat::defaultsFor(core::FormatKind::Percent));
                model.setCellFormat(attached.id(), attached.rowIdAt(r), attached.colIdAt(c), formatId);
            }
        }
    }

    outTable = &attached;
    return core::Status::success();
}

} // namespace ousia::io
