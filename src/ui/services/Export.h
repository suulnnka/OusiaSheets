#pragma once

#include "core/model/Document.h"

#include <string>

namespace ousia::app {
class DocumentSession;
}

namespace ousia::ui {

// Files other than the native format (PRD section 7.4). Sheets and objects
// are painted through the canvas items into a temporary scene, so a PDF, a
// PNG and an SVG look exactly like the canvas; tables are written with the
// same display text the canvas shows.
namespace files {

// A sheet: every object of it, inactive (no row and column strips), on the
// sheet's canvas background.
bool sheetToPdf(const core::DocumentModel& document, core::EntityId sheetId, const std::string& path, std::string* error);
bool sheetToPng(const core::DocumentModel& document, core::EntityId sheetId, const std::string& path, double scale,
    std::string* error);
bool sheetToSvg(const core::DocumentModel& document, core::EntityId sheetId, const std::string& path, std::string* error);

// One object.
bool objectToPdf(const core::DocumentModel& document, core::EntityId objectId, const std::string& path, std::string* error);
bool objectToPng(const core::DocumentModel& document, core::EntityId objectId, const std::string& path, double scale,
    std::string* error);
bool objectToSvg(const core::DocumentModel& document, core::EntityId objectId, const std::string& path, std::string* error);

// A table or query table as delimited text; the first body row onwards unless
// *withBands*. A query table's result can be written straight from its rows.
bool gridToCsv(const core::DocumentModel& document, core::EntityId gridId, const std::string& path, char delimiter,
    bool withBands, std::string* error);

// The whole document as a JSON document (ousia_io).
bool documentToJson(const core::DocumentModel& document, const std::string& path, std::string* error);

// Reads a CSV, TSV or JSON file into a new table of the session's document
// (through ousia_io, then DocumentSession::adoptExternalChanges()).
// *sheetId* of kInvalidId means the active sheet; an empty *name* is derived
// from the file name.
bool importFile(app::DocumentSession& session, const std::string& path, core::EntityId sheetId, std::string* error);

} // namespace files
} // namespace ousia::ui
