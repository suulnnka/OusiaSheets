#include "app/RowSort.h"

#include "core/json/Json.h"
#include "core/model/Document.h"
#include "core/value/ValueFormatter.h"

#include <algorithm>
#include <cctype>
#include <string>

namespace ousia::app {
namespace {

// The key of a cell: numbers among numbers, display text among the rest.
struct SortKey {
    bool empty = false;
    bool number = false;
    double value = 0.0;
    std::string text;
};

SortKey keyOf(const core::CellValue& value, const std::string& defaultCurrency)
{
    SortKey key;
    if (value.isEmpty()) {
        key.empty = true;
    } else if (value.isNumeric()) {
        key.number = true;
        key.value = value.numeric().value();
    } else {
        const core::FormatContext context{0, defaultCurrency};
        key.text = core::ValueFormatter::text(value, core::CellFormat{}, context);
    }
    return key;
}

std::string lowered(std::string text)
{
    for (char& c : text) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

// Negative, zero or positive: how *a* orders before *b* when ascending.
// Empty cells are not compared here: they go last whichever way the column
// is sorted (see sortedRowOrder).
int compareKeys(const SortKey& a, const SortKey& b)
{
    if (a.number && b.number) {
        return a.value < b.value ? -1 : (b.value < a.value ? 1 : 0);
    }
    // A number among texts orders by the text it shows.
    const std::string left = lowered(a.number ? std::to_string(a.value) : a.text);
    const std::string right = lowered(b.number ? std::to_string(b.value) : b.text);
    if (left != right) {
        return left < right ? -1 : 1;
    }
    return 0;
}

} // namespace

std::vector<SortLevel> sortLevelsOf(const core::Table& table)
{
    std::vector<SortLevel> levels;
    const auto rules = core::Json::parse(table.sortRulesJson);
    if (!rules.has_value() || !rules->isArray()) {
        return levels;
    }
    for (const core::Json& rule : rules->elements()) {
        if (!rule.isObject() || !rule["colId"].isInteger()) {
            continue;
        }
        SortLevel level;
        level.colId = static_cast<core::EntityId>(rule["colId"].toInt());
        level.ascending = rule["ascending"].isBoolean() ? rule["ascending"].toBool() : true;
        if (table.colPos(level.colId) >= 0) {
            levels.push_back(level);
        }
    }
    return levels;
}

std::vector<core::EntityId> sortedRowOrder(const core::DocumentModel& model, const core::Table& table,
    const std::vector<SortLevel>& levels)
{
    // The columns to read, in level order; a level naming no column is skipped.
    std::vector<int> columns;
    std::vector<bool> ascending;
    for (const SortLevel& level : levels) {
        const int colPos = table.colPos(level.colId);
        if (colPos >= 0) {
            columns.push_back(colPos);
            ascending.push_back(level.ascending);
        }
    }

    const int headerRows = table.headerRows();
    const int footerRows = table.footerRows();
    std::vector<core::EntityId> order;
    order.reserve(table.rows.size());
    for (int row = 0; row < headerRows; ++row) {
        order.push_back(table.rowIdAt(row));
    }

    // The sort keys of every body row are found once; stable_sort keeps the
    // original order of rows with equal keys.
    std::vector<int> body;
    std::vector<std::vector<SortKey>> keys;
    const std::string& currency = model.settings().defaultCurrency;
    for (int row = headerRows; row < table.rowCount() - footerRows; ++row) {
        std::vector<SortKey> rowKeys;
        rowKeys.reserve(columns.size());
        for (const int col : columns) {
            rowKeys.push_back(keyOf(table.valueAt(row, col), currency));
        }
        body.push_back(row);
        keys.push_back(std::move(rowKeys));
    }
    std::stable_sort(body.begin(), body.end(), [&keys, &ascending, headerRows](int a, int b) {
        const std::vector<SortKey>& left = keys[static_cast<std::size_t>(a - headerRows)];
        const std::vector<SortKey>& right = keys[static_cast<std::size_t>(b - headerRows)];
        for (std::size_t i = 0; i < left.size(); ++i) {
            if (left[i].empty != right[i].empty) {
                return !left[i].empty; // empty cells last, ascending or not
            }
            const int compared = compareKeys(left[i], right[i]);
            if (compared != 0) {
                return ascending[i] ? compared < 0 : compared > 0;
            }
        }
        return false;
    });
    for (const int row : body) {
        order.push_back(table.rowIdAt(row));
    }
    for (int row = table.rowCount() - footerRows; row < table.rowCount(); ++row) {
        order.push_back(table.rowIdAt(row));
    }
    return order;
}

std::string sortRulesJson(const std::vector<SortLevel>& levels)
{
    core::Json rules = core::Json::array();
    for (const SortLevel& level : levels) {
        core::Json rule = core::Json::object();
        rule.set("colId", static_cast<std::int64_t>(level.colId));
        rule.set("ascending", level.ascending);
        rules.push_back(std::move(rule));
    }
    return rules.dump();
}

} // namespace ousia::app
