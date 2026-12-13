#pragma once

#include "core/model/Document.h"
#include "core/util/Status.h"

#include <string>
#include <string_view>
#include <vector>

namespace ousia::io {

// One imported cell before interpretation: the source text, or raw JSON for
// nested documents that bypass the typed-input rules.
struct ImportedCell {
    std::string text;
    bool asJson = false;
};

// Attaches a new table holding *cells* (a full rectangle, outer vector = rows).
// The table gets *headerRows* / *headerCols* bands, is placed below the
// existing objects of the sheet (x = 120) and every column width is fitted to
// its content. Cells are interpreted like typed input; percent input receives
// the default percent format. Events are recorded through the model.
core::Status attachImportedTable(core::DocumentModel& model, core::EntityId sheetId, const std::string& name,
    int headerRows, int headerCols, std::vector<std::vector<ImportedCell>> cells, core::Table*& outTable);

// Rough pixel width of *text* at 12 pt (ASCII ~ 7 px, full-width ~ 13 px),
// without padding.
double estimatedTextWidth(std::string_view text);

} // namespace ousia::io
