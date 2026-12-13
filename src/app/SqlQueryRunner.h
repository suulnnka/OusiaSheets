#pragma once

#include "core/model/QueryTable.h"
#include "formula/FormulaEngine.h"

#include <functional>
#include <string>

namespace ousia::sql {
class SqlQueryEngine;
}

namespace ousia::app {

// Runs the SQL of the query tables through the read-only engine (doc 06).
// Installed on the formula engine, which calls it in dependency order.
class SqlQueryRunner : public formula::QueryRunner {
public:
    SqlQueryRunner(sql::SqlQueryEngine& engine, const core::DocumentModel& model);

    Run run(const core::QueryTable& table) override;

    // The document's structure changed: the virtual tables are rebuilt
    // before the next statement runs.
    void markSchemaDirty() { schemaDirty_ = true; }
    // Asks whether the document's structure is stale by someone else's
    // bookkeeping (the coordinator's flag), checked before every statement.
    void setStaleCheck(std::function<bool()> check) { staleCheck_ = std::move(check); }
    // The schema was rebuilt elsewhere: the next statement can run at once.
    void schemaRefreshed() { schemaDirty_ = false; }
    bool schemaDirty() const { return schemaDirty_; }

    // Polled while a statement runs; returning true aborts it.
    void setCancelChecker(std::function<bool()> checker);

private:
    sql::SqlQueryEngine& engine_;
    const core::DocumentModel& model_;
    std::function<bool()> cancelChecker_;
    std::function<bool()> staleCheck_;
    bool schemaDirty_ = true;
};

} // namespace ousia::app
