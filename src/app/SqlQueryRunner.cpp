#include "app/SqlQueryRunner.h"

#include "core/util/Text.h"
#include "sql/SqlQueryEngine.h"

namespace ousia::app {

SqlQueryRunner::SqlQueryRunner(sql::SqlQueryEngine& engine, const core::DocumentModel& model)
    : engine_(engine)
    , model_(model)
{
}

formula::QueryRunner::Run SqlQueryRunner::run(const core::QueryTable& table)
{
    Run out;
    if (core::trimCopy(table.sqlText).empty()) {
        out.error = "查询为空：请在检查器中输入 SQL";
        return out;
    }
    // Either flag will do: this one, or the coordinator's for the changes
    // that were made while a unit of work was still in progress.
    if (schemaDirty_ || (staleCheck_ && staleCheck_())) {
        const core::Status status = engine_.refreshSchema(model_);
        if (!status.ok) {
            out.error = status.message;
            return out;
        }
        schemaDirty_ = false;
    }
    engine_.setCancelChecker(cancelChecker_);
    const sql::SqlRun result = engine_.run(table.sqlText);
    if (!result.ok()) {
        out.error = std::string(sql::sqlErrorLabel(result.error.kind)) + ": " + result.error.message;
        return out;
    }
    out.ok = true;
    out.result = result.output.toQueryResult();
    out.sources.reserve(result.output.sourceGrids.size());
    for (const core::EntityId gridId : result.output.sourceGrids) {
        // kInvalidId as the column means "every column of the grid".
        out.sources.push_back(formula::GridColumnRef{gridId, core::kInvalidId});
    }
    return out;
}

void SqlQueryRunner::setCancelChecker(std::function<bool()> checker)
{
    cancelChecker_ = std::move(checker);
}

} // namespace ousia::app
