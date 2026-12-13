#include "io/JsonCodec.h"

#include "io/TableImport.h"
#include "core/util/ColumnLabel.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ousia::io {
namespace {

// Turns a scalar JSON value into the text fed to the typed-input rules.
// Nested documents are marked asJson so that they keep their exact JSON text.
ImportedCell importedCellFromJson(const core::Json& value)
{
    ImportedCell cell;
    switch (value.type()) {
    case core::Json::Type::Null:
        break; // null leaves the cell empty
    case core::Json::Type::Boolean:
        cell.text = value.toBool() ? "true" : "false";
        break;
    case core::Json::Type::Integer:
    case core::Json::Type::Real:
        cell.text = value.dump(); // canonical number text ("42", "-2.5")
        break;
    case core::Json::Type::String:
        cell.text = value.toString();
        break;
    case core::Json::Type::Array:
    case core::Json::Type::Object:
        cell.text = value.dump();
        cell.asJson = true;
        break;
    }
    return cell;
}

// Builds the exported JSON value of one cell; blank cells become null.
core::Json exportedValue(const core::Grid& grid, const int rowPos, const int colPos, const bool formatted,
    const core::FormatPool* formats, const core::FormatContext& context)
{
    const core::CellValue& value = grid.valueAt(rowPos, colPos);
    if (value.isEmpty()) {
        return core::Json(nullptr);
    }
    if (formatted) {
        const std::int32_t formatId = grid.formatIdAt(rowPos, colPos);
        const core::CellFormat* pooled = formatId != 0 && formats != nullptr ? formats->find(formatId) : nullptr;
        return core::Json(core::ValueFormatter::text(value, pooled != nullptr ? *pooled : core::CellFormat{}, context));
    }
    switch (value.type()) {
    case core::CellValueType::Boolean:
        return core::Json(value.boolean());
    case core::CellValueType::Number:
    case core::CellValueType::DateTime:
    case core::CellValueType::Duration: {
        // Integral magnitudes export without a fraction, like canonical JSON.
        const double raw = value.number();
        if (!std::isfinite(raw)) {
            return core::Json(nullptr); // JSON has no NaN or infinity
        }
        if (std::floor(raw) == raw && std::abs(raw) <= 9.0e15) {
            return core::Json(static_cast<std::int64_t>(raw));
        }
        return core::Json(raw);
    }
    case core::CellValueType::String:
        return core::Json(value.text());
    case core::CellValueType::Json: {
        // Stored documents re-export as structure, not as an escaped string.
        if (const auto parsed = core::Json::parse(value.text()); parsed.has_value()) {
            return *parsed;
        }
        return core::Json(value.text());
    }
    case core::CellValueType::Error:
        return core::Json(value.toPlainString());
    case core::CellValueType::Empty:
    case core::CellValueType::Computed:
        break;
    }
    return core::Json(nullptr);
}

std::string dumpJsonExport(const core::Grid& grid, const bool formatted, const core::FormatPool* formats,
    const core::FormatContext& context)
{
    const int headerRow = grid.headerRows() - 1;
    core::Json array = core::Json::array();
    for (int rowPos = grid.firstBodyRow(); rowPos < grid.rowCount(); ++rowPos) {
        if (grid.isRowHidden(rowPos)) {
            continue;
        }
        core::Json row = core::Json::object();
        for (int colPos = 0; colPos < grid.colCount(); ++colPos) {
            if (grid.isColHidden(colPos)) {
                continue;
            }
            // Key: the header text of the last header row, column letters as
            // the fallback for unlabelled columns.
            std::string key = grid.valueAt(headerRow, colPos).toPlainString();
            if (key.empty()) {
                key = core::columnLabel(colPos);
            }
            row.set(key, exportedValue(grid, rowPos, colPos, formatted, formats, context));
        }
        array.push_back(std::move(row));
    }
    return array.dump();
}

} // namespace

core::Status importJson(core::DocumentModel& model, const core::EntityId sheetId, const std::string_view text,
    const std::string& name, core::Table*& outTable)
{
    outTable = nullptr;

    std::string parserError;
    const std::optional<core::Json> document = core::Json::parse(text, &parserError);
    if (!document.has_value()) {
        return core::Status::failure("JSON import", parserError);
    }

    // Accepted shapes: array of objects, array of arrays (first row = header)
    // and a single object (treated as a one-row array of objects).
    const bool isObject = document->isObject();
    const bool isNonEmptyArray = document->isArray() && !document->empty();
    if (!isObject && !isNonEmptyArray) {
        const std::string detail = document->isString() ? "got a string"
            : document->isArray()                       ? "the array is empty"
                                                        : "got a scalar";
        return core::Status::failure("JSON import",
            "expected an array of objects or an array of arrays (" + detail + ")");
    }

    std::vector<std::string> headers;
    std::vector<std::vector<ImportedCell>> dataRows;
    const core::Json& first = (*document)[static_cast<std::size_t>(0)];

    if (isObject) {
        // Object keys are stored sorted; first-seen order therefore walks the
        // rows in array order and the keys of each object in map order.
        headers.reserve(document->size());
        std::vector<ImportedCell> row;
        row.reserve(document->size());
        for (const auto& [key, value] : document->items()) {
            headers.push_back(key);
            row.push_back(importedCellFromJson(value));
        }
        dataRows.push_back(std::move(row));
    } else if (first.isArray()) {
        // Array of arrays: the first inner array is the required header row.
        for (const core::Json& entry : first.elements()) {
            headers.push_back(entry.toString());
        }
        if (headers.empty()) {
            return core::Status::failure("JSON import", "the first row must be a non-empty header array");
        }
        int index = 2; // element 0 is the header row, consumed above
        const core::Json::Array& elements = document->elements();
        for (std::size_t i = 1; i < elements.size(); ++i) {
            const core::Json& element = elements[i];
            if (!element.isArray()) {
                return core::Status::failure("JSON import", "row " + std::to_string(index) + " is not an array");
            }
            std::vector<ImportedCell> row;
            row.reserve(element.size());
            for (const core::Json& value : element.elements()) {
                row.push_back(importedCellFromJson(value));
            }
            dataRows.push_back(std::move(row));
            ++index;
        }
    } else if (first.isObject()) {
        // Array of objects: the header collects every key when first seen.
        std::unordered_set<std::string> seen;
        for (const core::Json& element : document->elements()) {
            if (!element.isObject()) {
                return core::Status::failure("JSON import", "every row must be an object");
            }
            for (const auto& [key, value] : element.items()) {
                if (seen.insert(key).second) {
                    headers.push_back(key);
                }
            }
        }
        dataRows.reserve(document->size());
        for (const core::Json& element : document->elements()) {
            std::vector<ImportedCell> row;
            row.reserve(headers.size());
            for (const std::string& key : headers) {
                const core::Json* value = element.find(key);
                row.push_back(value != nullptr ? importedCellFromJson(*value) : ImportedCell{});
            }
            dataRows.push_back(std::move(row));
        }
    } else {
        return core::Status::failure("JSON import", "expected an array of objects or an array of arrays");
    }

    // Layout: keys/headers fill the header row, the header column stays free
    // for row titles. Corner at (0, 0), headers at (0, 1..n), data at (1.., 1..).
    std::size_t width = headers.size();
    for (const auto& row : dataRows) {
        width = std::max(width, row.size());
    }
    std::vector<std::vector<ImportedCell>> cells(dataRows.size() + 1, std::vector<ImportedCell>(width + 1));
    for (std::size_t column = 0; column < headers.size(); ++column) {
        cells.front()[column + 1].text = headers[column];
    }
    for (std::size_t r = 0; r < dataRows.size(); ++r) {
        auto& target = cells[r + 1];
        for (std::size_t column = 0; column < dataRows[r].size(); ++column) {
            target[column + 1] = std::move(dataRows[r][column]);
        }
    }
    return attachImportedTable(model, sheetId, name, 1, 1, std::move(cells), outTable);
}

std::string exportJson(const core::Grid& grid, const bool formatted, const core::FormatContext& context)
{
    return dumpJsonExport(grid, formatted, nullptr, context);
}

std::string exportJson(const core::Grid& grid, const bool formatted, const core::FormatPool* formats,
    const core::FormatContext& context)
{
    return dumpJsonExport(grid, formatted, formats, context);
}

} // namespace ousia::io
