#include "app/commands/Commands.h"

#include "core/model/Document.h"

namespace ousia::app {

// ---- SetDocumentSettingsCommand -------------------------------------------------------------

SetDocumentSettingsCommand::SetDocumentSettingsCommand(core::DocumentSettings settings)
    : settings_(settings)
{
}

std::string SetDocumentSettingsCommand::label() const
{
    return "更改文稿设置";
}

bool SetDocumentSettingsCommand::execute(CommandContext& ctx, std::string& /*error*/)
{
    previous_ = ctx.model.settings();
    ctx.model.setSettings(settings_);
    return true;
}

void SetDocumentSettingsCommand::undo(CommandContext& ctx)
{
    ctx.model.setSettings(previous_);
}

// ---- SetCustomFunctionsCommand --------------------------------------------------------------

SetCustomFunctionsCommand::SetCustomFunctionsCommand(std::vector<core::CustomFunction> functions)
    : functions_(std::move(functions))
{
}

std::string SetCustomFunctionsCommand::label() const
{
    return "更新 JS 函数库";
}

bool SetCustomFunctionsCommand::execute(CommandContext& ctx, std::string& /*error*/)
{
    previous_ = ctx.model.customFunctions();
    ctx.model.setCustomFunctions(functions_);
    return true;
}

void SetCustomFunctionsCommand::undo(CommandContext& ctx)
{
    ctx.model.setCustomFunctions(previous_);
}

// ---- SetSqlQueriesCommand -------------------------------------------------------------------

SetSqlQueriesCommand::SetSqlQueriesCommand(std::vector<core::SavedSqlQuery> queries)
    : queries_(std::move(queries))
{
}

std::string SetSqlQueriesCommand::label() const
{
    return "保存 SQL 查询";
}

bool SetSqlQueriesCommand::execute(CommandContext& ctx, std::string& /*error*/)
{
    previous_ = ctx.model.sqlQueries();
    ctx.model.setSqlQueries(queries_);
    return true;
}

void SetSqlQueriesCommand::undo(CommandContext& ctx)
{
    ctx.model.setSqlQueries(previous_);
}

} // namespace ousia::app
