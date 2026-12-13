#pragma once

#include "core/model/Document.h"

#include <cstdint>
#include <string>
#include <vector>

namespace ousia::formula {
class FormulaEngine;
}
namespace ousia::storage {
class SqliteDocumentRepository;
}

namespace ousia::app {

// Everything a command needs to change the document (doc 02 section 4).
struct CommandContext {
    core::DocumentModel& model;
    formula::FormulaEngine& formulaEngine;
    // Closed while the document has no file yet; commands must not depend on it.
    storage::SqliteDocumentRepository& repository;
    // The events the model emitted since the unit of work began. Commands do
    // not write here: the model does, through its event sink.
    std::vector<core::DocumentChangeEvent> events;
};

// One reversible user action. The stack calls execute() (or undo()), then
// hands CommandContext::events to the session, which recalculates and
// persists them.
//
// A command changes the model only through DocumentModel, so that every
// change is reported; a column's formula is installed through
// FormulaEngine::setColumnFormula and removed through clearColumnFormula. A
// command needs no knowledge of files, the dependency graph or recalculation.
class ICommand {
public:
    virtual ~ICommand() = default;

    // "编辑单元格 B3", shown by the edit menu.
    virtual std::string label() const = 0;
    // Commands of one class that return the same non-zero id may be folded
    // into one undo step, such as typing over the same cell twice in a row.
    virtual std::uint64_t mergeId() const { return 0; }
    // Folds *next* into this one. *next* has already been executed; true when
    // this command now undoes both.
    virtual bool tryMerge(const ICommand& next) { return (void)next, false; }

    // Applies the change. False (with *error* set) when it cannot be done;
    // the model is then exactly as it was.
    virtual bool execute(CommandContext& ctx, std::string& error) = 0;
    // Takes the change back. Redo is a second execute().
    virtual void undo(CommandContext& ctx) = 0;
};

} // namespace ousia::app
