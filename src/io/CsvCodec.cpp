#include "io/CsvCodec.h"

#include "io/TableImport.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <limits>
#include <string>

namespace ousia::io {
namespace {

constexpr std::string_view kUtf8Bom = "\xEF\xBB\xBF";
// Separators considered by the auto-detection, in preference order.
constexpr std::array<char, 4> kSeparatorCandidates = {',', ';', '\t', '|'};
// Auto-detection samples the first few non-empty lines only; a full scan of a
// huge file would waste time for a guess that one bad line can invalidate.
constexpr int kAutoDetectLines = 10;

bool isBlank(char c)
{
    return c == ' ' || c == '\t';
}

// Rough parse of the first *kAutoDetectLines* non-empty lines that counts,
// quote-aware, how often each candidate separator occurs per line.
char detectSeparator(std::string_view text)
{
    struct LineCount {
        std::array<int, 4> separators = {};
        int characters = 0;
    };

    std::array<LineCount, kAutoDetectLines> lines;
    int lineCount = 0;
    LineCount current;
    bool inQuotes = false;

    std::size_t i = 0;
    while (i < text.size()) {
        const char c = text[i];
        if (inQuotes) {
            if (c == '"') {
                if (i + 1 < text.size() && text[i + 1] == '"') {
                    ++i; // doubled quote: stays inside
                } else {
                    inQuotes = false;
                }
            } else {
                ++current.characters;
            }
            ++i;
            continue;
        }
        if (c == '"') {
            inQuotes = true;
            ++current.characters;
            ++i;
            continue;
        }
        if (c == '\n' || c == '\r') {
            // \r\n counts as a single break; a lone \r ends the line as well.
            if (c == '\r' && i + 1 < text.size() && text[i + 1] == '\n') {
                ++i;
            }
            ++i;
            if (current.characters > 0 && lineCount < kAutoDetectLines) {
                lines[static_cast<std::size_t>(lineCount)] = current;
                ++lineCount;
            }
            current = LineCount{};
            continue;
        }
        for (std::size_t k = 0; k < kSeparatorCandidates.size(); ++k) {
            if (c == kSeparatorCandidates[k]) {
                ++current.separators[k];
            }
        }
        if (!isBlank(c)) {
            ++current.characters;
        }
        ++i;
    }
    if (current.characters > 0 && lineCount < kAutoDetectLines) {
        lines[static_cast<std::size_t>(lineCount)] = current;
        ++lineCount;
    }

    // The winner is the separator with the most columns that appears on every
    // sampled line; a separator that only occurs on some lines is noise.
    std::size_t best = kSeparatorCandidates.size();
    int bestScore = 0;
    for (std::size_t k = 0; k < kSeparatorCandidates.size(); ++k) {
        int minimum = std::numeric_limits<int>::max();
        for (int line = 0; line < lineCount; ++line) {
            minimum = std::min(minimum, lines[static_cast<std::size_t>(line)].separators[k]);
        }
        if (lineCount == 0 || minimum < 1 || minimum <= bestScore) {
            continue;
        }
        bestScore = minimum;
        best = k;
    }
    return best < kSeparatorCandidates.size() ? kSeparatorCandidates[best] : ',';
}

// Excel-compatible quoting: quote exactly when plain text would be ambiguous.
bool needsQuotes(std::string_view field, char separator)
{
    if (field.find(separator) != std::string_view::npos || field.find('"') != std::string_view::npos
        || field.find('\n') != std::string_view::npos || field.find('\r') != std::string_view::npos) {
        return true;
    }
    // Surrounding blanks would be stripped by spreadsheet applications.
    return isBlank(field.front()) || isBlank(field.back());
}

void appendQuoted(std::string& out, std::string_view field)
{
    out.push_back('"');
    for (const char c : field) {
        if (c == '"') {
            out.push_back('"');
        }
        out.push_back(c);
    }
    out.push_back('"');
}

void appendField(std::string& out, std::string_view field, char separator, bool soleField)
{
    // A lone empty field would be dropped by the parser as a blank last line,
    // so the round trip needs the explicit quotes.
    if (!field.empty() ? needsQuotes(field, separator) : soleField) {
        appendQuoted(out, field);
    } else {
        out.append(field);
    }
}

std::string formatPoolText(const core::Grid& grid, int rowPos, int colPos, const core::FormatPool* formats,
    const core::FormatContext& context)
{
    const core::CellValue& value = grid.valueAt(rowPos, colPos);
    if (value.isEmpty()) {
        return {};
    }
    const std::int32_t formatId = grid.formatIdAt(rowPos, colPos);
    const core::CellFormat* pooled = formatId != 0 && formats != nullptr ? formats->find(formatId) : nullptr;
    return core::ValueFormatter::text(value, pooled != nullptr ? *pooled : core::CellFormat{}, context);
}

} // namespace

core::Status parseDelimited(const std::string_view text, const DelimitedFormat& format, DelimitedData& data)
{
    data.rows.clear();
    std::string_view rest = text;
    if (rest.starts_with(kUtf8Bom)) {
        rest.remove_prefix(kUtf8Bom.size());
    }
    data.separator = format.separator != 0 ? format.separator : detectSeparator(rest);
    const char separator = data.separator;

    std::vector<std::string> row;
    std::string field;
    bool inQuotes = false;
    bool rowActive = false; // at least one byte consumed for the current row
    bool pendingBlankRow = false; // a blank line kept only when content follows
    int lineNumber = 1;
    int quoteLine = 1; // line where the current quoted field was opened

    const auto flushPendingBlank = [&data, &pendingBlankRow]() {
        if (pendingBlankRow) {
            data.rows.emplace_back();
            pendingBlankRow = false;
        }
    };
    const auto finishRow = [&]() {
        flushPendingBlank();
        row.push_back(std::move(field));
        field.clear();
        if (row.size() == 1 && row.front().empty() && !rowActive) {
            pendingBlankRow = true;
        } else {
            data.rows.push_back(std::move(row));
        }
        row.clear();
        rowActive = false;
    };

    std::size_t i = 0;
    while (i < rest.size()) {
        const char c = rest[i];
        if (inQuotes) {
            rowActive = true;
            if (c == '"') {
                if (i + 1 < rest.size() && rest[i + 1] == '"') {
                    field.push_back('"');
                    i += 2;
                } else {
                    inQuotes = false;
                    ++i;
                }
            } else {
                if (c == '\n') {
                    ++lineNumber;
                }
                field.push_back(c);
                ++i;
            }
            continue;
        }
        switch (c) {
        case '"':
            if (field.empty()) {
                inQuotes = true;
                quoteLine = lineNumber;
            } else {
                field.push_back('"'); // lenient: a stray quote stays literal
            }
            rowActive = true;
            ++i;
            break;
        case '\n':
            finishRow();
            ++lineNumber;
            ++i;
            break;
        case '\r':
            if (i + 1 < rest.size() && rest[i + 1] == '\n') {
                ++i;
            }
            finishRow();
            ++lineNumber;
            ++i;
            break;
        default:
            if (c == separator) {
                row.push_back(std::move(field));
                field.clear();
                rowActive = true;
            } else {
                field.push_back(c);
                rowActive = true;
            }
            ++i;
            break;
        }
    }

    if (inQuotes) {
        data.rows.clear();
        return core::Status::failure("CSV parse", "unterminated quoted field starting at line "
                + std::to_string(quoteLine));
    }
    if (rowActive || !row.empty() || !field.empty()) {
        finishRow();
    }

    // Pad every row to the width of the widest row.
    std::size_t width = 0;
    for (const auto& padded : data.rows) {
        width = std::max(width, padded.size());
    }
    for (auto& padded : data.rows) {
        padded.resize(width);
    }
    return core::Status::success();
}

std::string encodeDelimited(const std::vector<std::vector<std::string>>& rows, char separator)
{
    if (separator == 0) {
        separator = ',';
    }
    std::string out;
    bool firstRow = true;
    for (const auto& row : rows) {
        if (!firstRow) {
            out += "\r\n";
        }
        firstRow = false;
        const bool soleField = row.size() == 1;
        bool firstField = true;
        for (const auto& field : row) {
            if (!firstField) {
                out.push_back(separator);
            }
            firstField = false;
            appendField(out, field, separator, soleField);
        }
    }
    return out;
}

core::Status importDelimited(core::DocumentModel& model, const core::EntityId sheetId, const std::string_view text,
    const DelimitedFormat& format, const std::string& name, core::Table*& outTable)
{
    outTable = nullptr;
    DelimitedData data;
    if (core::Status parsed = parseDelimited(text, format, data); !parsed) {
        return parsed;
    }
    // The parsed rectangle maps directly onto the table: the first CSV line
    // becomes the header row (row 0, the column titles), the rest the data
    // rows. Without a header line they all are data rows.
    std::vector<std::vector<ImportedCell>> cells;
    cells.reserve(data.rows.size());
    for (auto& row : data.rows) {
        std::vector<ImportedCell> cellsRow;
        cellsRow.reserve(row.size());
        for (auto& field : row) {
            cellsRow.push_back(ImportedCell{std::move(field), false});
        }
        cells.push_back(std::move(cellsRow));
    }
    return attachImportedTable(model, sheetId, name, format.hasHeader, std::move(cells), outTable);
}

std::string exportDelimited(const core::Grid& grid, const char separator, const bool formatted,
    const core::FormatContext& context)
{
    return exportDelimited(grid, separator, formatted, nullptr, context);
}

std::string exportDelimited(const core::Grid& grid, const char separator, const bool formatted,
    const core::FormatPool* formats, const core::FormatContext& context)
{
    std::string out;
    bool firstLine = true;
    for (int rowPos = 0; rowPos < grid.rowCount(); ++rowPos) {
        if (grid.isRowHidden(rowPos)) {
            continue;
        }
        if (!firstLine) {
            out += "\r\n";
        }
        firstLine = false;
        bool firstField = true;
        for (int colPos = 0; colPos < grid.colCount(); ++colPos) {
            if (grid.isColHidden(colPos)) {
                continue;
            }
            if (!firstField) {
                out.push_back(separator);
            }
            firstField = false;
            const std::string text = formatted ? formatPoolText(grid, rowPos, colPos, formats, context)
                                               : grid.valueAt(rowPos, colPos).toPlainString();
            appendField(out, text, separator, false);
        }
    }
    return out;
}

} // namespace ousia::io
