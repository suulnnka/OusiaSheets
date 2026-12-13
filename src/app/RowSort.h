#pragma once

#include "core/model/Table.h"

#include <string>
#include <vector>

namespace ousia::core {
class DocumentModel;
}

namespace ousia::app {

// One level of a table's sort (doc 01 section 7.2).
struct SortLevel {
    core::EntityId colId = core::kInvalidId;
    bool ascending = true;
};

// The levels of the table's sort rules (tables.sort_rules_json: a list of
// {"colId": …, "ascending": …}); those naming a column the table no longer
// has are left out.
std::vector<SortLevel> sortLevelsOf(const core::Table& table);

// The visual order of the table's rows with its body sorted by *levels*:
// header rows stay on top, footer rows at the bottom, numbers compare as
// numbers when both sides are numeric and as display text otherwise, empty
// cells sort last, and rows with equal keys keep their order. An empty
// *levels* gives the order as it is. *model* supplies the document's default
// currency, which the display text of a cell may use.
std::vector<core::EntityId> sortedRowOrder(const core::DocumentModel& model, const core::Table& table,
    const std::vector<SortLevel>& levels);

// The rules JSON of *levels*, the way the inspector and the header menu write it.
std::string sortRulesJson(const std::vector<SortLevel>& levels);

} // namespace ousia::app
