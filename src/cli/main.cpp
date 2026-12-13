// ousia-cli: the headless tool (doc 02 section 1): recalculates, converts and
// inspects .ousia documents without the user interface, so that the kernel
// libraries can be driven from scripts and other programs.
//
//   ousia-cli new        <file.ousia>
//   ousia-cli info       <file.ousia>
//   ousia-cli tables     <file.ousia>
//   ousia-cli recalc     <file.ousia>
//   ousia-cli set        <file.ousia> <table> <cell> <value> [<cell> <value> ...] [--sheet <sheet>]
//   ousia-cli cells      <file.ousia> <table> [--sheet <sheet>] [--raw] [--delimiter <c>]
//   ousia-cli export     csv|json <file.ousia> <table> [--out <path>] [--sheet <sheet>] [--raw] [--delimiter <c>]
//   ousia-cli import     csv|json <file.ousia> <path> [--sheet <sheet>] [--name <table>] [--no-header] [--delimiter <c>]
//   ousia-cli sql        <file.ousia> "<SELECT ...>"
//   ousia-cli eval       <file.ousia> "<expression>"
//
// A value that starts with "=" is a formula; anything else is read like text
// typed into a cell (number, date, boolean, text).

#include "core/model/Document.h"
#include "core/model/QueryTable.h"
#include "core/model/Table.h"
#include "core/types/CellFormat.h"
#include "core/util/ColumnLabel.h"
#include "core/value/InputParser.h"
#include "formula/FormulaEngine.h"
#include "io/CsvCodec.h"
#include "io/JsonCodec.h"
#include "sql/SqlQueryEngine.h"
#include "storage/DocumentRepository.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace ousia;
using ousia::core::EntityId;

struct Options {
    std::string file;
    std::string table;
    std::string sheet;
    std::string out;
    std::string name;
    std::string delimiter;
    bool raw = false;
    bool noHeader = false;
    std::vector<std::string> positional;
};

int usage()
{
    std::cout << "usage: ousia-cli <command> ...\n"
                 "  new    <file.ousia>                    create an empty document\n"
                 "  info   <file.ousia>                    sheets, tables and cell counts\n"
                 "  tables <file.ousia>                    list tables and query tables\n"
                 "  recalc <file.ousia>                    recompute every formula and query table\n"
                 "  set    <file.ousia> <table> <cell> <value> [...]   cell like B3; \"=...\" is a formula\n"
                 "  cells  <file.ousia> <table>            print a table as delimited text\n"
                 "  export csv|json <file.ousia> <table> [--out <path>]\n"
                 "  import csv|json <file.ousia> <path> [--name <table>] [--no-header]\n"
                 "  sql    <file.ousia> \"<SELECT ...>\"      run a read-only statement\n"
                 "  eval   <file.ousia> \"<expression>\"     evaluate a formula expression\n"
                 "options: --sheet <name>  --raw  --delimiter <char>\n";
    return 2;
}

int fail(const std::string& message)
{
    std::cerr << "ousia-cli: " << message << '\n';
    return 1;
}

bool readText(const std::string& path, std::string& text)
{
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return false;
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    text = buffer.str();
    return true;
}

bool writeText(const std::string& path, std::string_view text)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    return static_cast<bool>(out);
}

// Parses "--key value" and flags; everything else is positional.
bool parseOptions(int argc, char** argv, Options& options)
{
    for (int i = 0; i < argc; ++i) {
        const std::string_view arg = argv[i];
        const auto value = [&](std::string& target) {
            if (i + 1 >= argc) {
                return false;
            }
            target = argv[++i];
            return true;
        };
        if (arg == "--sheet") {
            if (!value(options.sheet)) {
                return false;
            }
        } else if (arg == "--out") {
            if (!value(options.out)) {
                return false;
            }
        } else if (arg == "--name") {
            if (!value(options.name)) {
                return false;
            }
        } else if (arg == "--delimiter") {
            if (!value(options.delimiter)) {
                return false;
            }
        } else if (arg == "--raw") {
            options.raw = true;
        } else if (arg == "--no-header") {
            options.noHeader = true;
        } else if (arg.rfind("--", 0) == 0) {
            return false;
        } else {
            options.positional.push_back(std::string(arg));
        }
    }
    return true;
}

char delimiterOf(const Options& options, char fallback)
{
    if (options.delimiter.empty()) {
        return fallback;
    }
    if (options.delimiter == "\\t" || options.delimiter == "tab") {
        return '\t';
    }
    return options.delimiter.front();
}

// A document with its engines; whatever a command needs.
struct Session {
    storage::SqliteDocumentRepository repository;
    core::DocumentModel model;
    std::unique_ptr<formula::FormulaEngine> formulas;
    std::unique_ptr<sql::SqlQueryEngine> sql;

    // Runs the SQL of the query tables through the read-only engine.
    class Runner : public formula::QueryRunner {
    public:
        explicit Runner(Session& session)
            : session_(session)
        {
        }

        Run run(const core::QueryTable& table) override
        {
            Run out;
            if (const core::Status status = session_.sql->refreshSchema(session_.model); !status.ok) {
                out.error = "无法构建 SQL 结构: " + status.message;
                return out;
            }
            const sql::SqlRun run = session_.sql->run(table.sqlText);
            if (!run.ok()) {
                out.error = std::string(sql::sqlErrorLabel(run.error.kind)) + ": " + run.error.message;
                return out;
            }
            out.ok = true;
            out.result = run.output.toQueryResult();
            for (const EntityId gridId : run.output.sourceGrids) {
                out.sources.push_back(formula::GridColumnRef{gridId, core::kInvalidId});
            }
            return out;
        }

    private:
        Session& session_;
    };

    bool open(const std::string& path, std::unique_ptr<Runner>* runner)
    {
        if (const core::Status status = repository.open(path, model); !status.ok) {
            std::cerr << "ousia-cli: cannot open " << path << ": " << status.message << '\n';
            return false;
        }
        formulas = std::make_unique<formula::FormulaEngine>(model);
        formulas->rebuildAll();
        formulas->loadCustomFunctions();
        sql = std::make_unique<sql::SqlQueryEngine>();
        if (runner != nullptr) {
            *runner = std::make_unique<Runner>(*this);
            formulas->setQueryRunner(runner->get());
            for (const core::Grid* grid : model.grids()) {
                if (grid->isQueryTable()) {
                    formulas->setQueryTable(grid->id(), {});
                }
            }
        }
        return true;
    }
};

// The sheet named on the command line, else the active one, else the first.
core::Sheet* sheetOf(core::DocumentModel& model, const Options& options)
{
    if (!options.sheet.empty()) {
        return model.sheetByName(options.sheet);
    }
    const core::EntityId active = model.settings().activeSheetId;
    core::Sheet* sheet = active != core::kInvalidId ? model.sheetById(active) : nullptr;
    return sheet != nullptr ? sheet : (model.sheets().empty() ? nullptr : model.sheetById(model.sheets().front().id));
}

// A table by name: on the given sheet first, then anywhere in the document.
core::Grid* gridOf(core::DocumentModel& model, const Options& options)
{
    if (options.table.empty()) {
        return nullptr;
    }
    if (core::Sheet* sheet = sheetOf(model, options); sheet != nullptr) {
        if (core::Grid* grid = model.gridByName(sheet->id, options.table)) {
            return grid;
        }
    }
    const std::size_t separator = options.table.rfind("::");
    if (separator != std::string::npos) {
        return model.gridByQualifiedPath(options.table.substr(0, separator), options.table.substr(separator + 2));
    }
    for (const core::Grid* grid : model.grids()) {
        if (grid->name() == options.table) {
            return const_cast<core::Grid*>(grid);
        }
    }
    return nullptr;
}

// "B3" -> { row 2, column 1 }.
std::optional<std::pair<int, int>> parseAddress(std::string_view text)
{
    std::size_t i = 0;
    int column = 0;
    while (i < text.size() && std::isalpha(static_cast<unsigned char>(text[i]))) {
        column = column * 26 + (std::toupper(static_cast<unsigned char>(text[i])) - 'A' + 1);
        ++i;
    }
    int row = 0;
    while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))) {
        row = row * 10 + (text[i] - '0');
        ++i;
    }
    if (i != text.size() || column == 0 || row == 0) {
        return std::nullopt;
    }
    return std::pair<int, int>{row - 1, column - 1};
}

int cmdNew(const Options& options)
{
    core::DocumentModel model;
    model.resetToNew();
    storage::SqliteDocumentRepository repository;
    if (const core::Status status = repository.create(options.file, model); !status.ok) {
        return fail("cannot create " + options.file + ": " + status.message);
    }
    if (const core::Status status = repository.close(); !status.ok) {
        return fail(status.message);
    }
    std::cout << "created " << options.file << '\n';
    return 0;
}

int cmdInfo(const Options& options)
{
    Session session;
    if (!session.open(options.file, nullptr)) {
        return 1;
    }
    const core::DocumentSettings& settings = session.model.settings();
    std::cout << "title: " << (settings.title.empty() ? "(untitled)" : settings.title) << '\n'
              << "sheets: " << session.model.sheets().size() << '\n';
    for (const core::Sheet& sheet : session.model.sheets()) {
        std::cout << "  sheet " << sheet.name << ": " << sheet.objects.size() << " object(s)\n";
        for (const auto& object : sheet.objects) {
            std::cout << "    " << core::objectTypeName(object->type()) << ' ' << object->name();
            if (const auto* table = dynamic_cast<const core::Table*>(object.get())) {
                std::cout << " (" << table->rowCount() << " x " << table->colCount() << ')';
            }
            std::cout << '\n';
        }
    }
    std::cout << "scripts: " << session.model.customFunctions().size() << '\n'
              << "saved queries: " << session.model.sqlQueries().size() << '\n'
              << "auto recalc: " << (settings.autoRecalc ? "on" : "off") << '\n';
    if (const core::Status status = session.repository.close(); !status.ok) {
        return fail(status.message);
    }
    return 0;
}

int cmdTables(const Options& options)
{
    Session session;
    if (!session.open(options.file, nullptr)) {
        return 1;
    }
    for (const core::Grid* grid : session.model.grids()) {
        std::cout << (grid->isQueryTable() ? "query  " : "table  ") << sql::SqlQueryEngine::qualifiedName(session.model, grid->id())
                  << "  " << grid->rowCount() << " x " << grid->colCount() << '\n';
    }
    if (const core::Status status = session.repository.close(); !status.ok) {
        return fail(status.message);
    }
    return 0;
}

// Writes the recalculated cached values of the formula cells to the file.
void persistFormulaResults(Session& session, const formula::RecalcReport& report)
{
    std::vector<core::DocumentChangeEvent> events;
    std::unordered_map<EntityId, std::vector<core::CellKey>> byTable;
    for (const core::CellKey& key : report.changedCells) {
        byTable[key.tableId].push_back(key);
    }
    for (const auto& [tableId, keys] : byTable) {
        core::DocumentChangeEvent event = core::DocumentChangeEvent::make(core::DocumentChangeEvent::Kind::CellsChanged, tableId);
        event.cells = keys;
        events.push_back(std::move(event));
    }
    for (const EntityId queryTableId : report.changedQueryTables) {
        events.push_back(core::DocumentChangeEvent::make(core::DocumentChangeEvent::Kind::ObjectChanged, queryTableId));
    }
    if (!events.empty()) {
        if (const core::Status status = session.repository.persist(session.model, events); !status.ok) {
            std::cerr << "ousia-cli: cannot save results: " << status.message << '\n';
        }
    }
}

int cmdRecalc(const Options& options)
{
    Session session;
    std::unique_ptr<Session::Runner> runner;
    if (!session.open(options.file, &runner)) {
        return 1;
    }
    const formula::RecalcReport report = session.formulas->recalcAll();
    persistFormulaResults(session, report);
    if (const core::Status status = session.repository.saveAll(session.model); !status.ok) {
        return fail(status.message);
    }
    std::cout << "formulas evaluated: " << report.evaluated << "\ncells changed: " << report.changedCells.size()
              << "\nquery tables refreshed: " << report.refreshed << "\ncycles: " << report.cycles.size() << '\n';
    if (const core::Status status = session.repository.close(); !status.ok) {
        return fail(status.message);
    }
    return report.cycles.empty() ? 0 : 3;
}

int cmdSet(Options options)
{
    if (options.positional.size() < 4 || (options.positional.size() - 2) % 2 != 0) {
        return usage();
    }
    options.file = options.positional[0];
    options.table = options.positional[1];
    Session session;
    if (!session.open(options.file, nullptr)) {
        return 1;
    }
    core::Grid* grid = gridOf(session.model, options);
    auto* table = dynamic_cast<core::Table*>(grid);
    if (table == nullptr) {
        return fail("no editable table named '" + options.table + "'");
    }
    for (std::size_t i = 2; i < options.positional.size(); i += 2) {
        const auto address = parseAddress(options.positional[i]);
        if (!address.has_value()) {
            return fail("'" + options.positional[i] + "' is not a cell address such as B3");
        }
        const auto& [row, col] = *address;
        if (row >= table->rowCount() || col >= table->colCount()) {
            return fail(options.positional[i] + " lies outside the table");
        }
        const std::string& text = options.positional[i + 1];
        const core::CellKey key{table->id(), table->rowIdAt(row), table->colIdAt(col)};
        if (const auto source = core::formulaSourceOf(text); source.has_value()) {
            std::string error;
            if (!session.formulas->setFormula(key, *source, &error)) {
                return fail("in " + options.positional[i] + ": " + error);
            }
        } else {
            core::Cell& cell = table->cellOrCreate(key.rowId, key.colId);
            if (cell.isFormula()) {
                session.formulas->unregisterCell(key);
                cell.formula.clear();
                cell.formulaIr.clear();
            }
            const core::CellFormat* format = session.model.formats().find(cell.formatId);
            cell.value = core::parseCellInput(text, format != nullptr ? *format : core::CellFormat{}).value;
            cell.cached = {};
        }
        session.model.noteCell(key.tableId, key.rowId, key.colId);
    }
    const formula::RecalcReport report = session.formulas->recalcAll();
    persistFormulaResults(session, report);
    if (const core::Status status = session.repository.saveAll(session.model); !status.ok) {
        return fail(status.message);
    }
    if (const core::Status status = session.repository.close(); !status.ok) {
        return fail(status.message);
    }
    return 0;
}

int cmdCells(const Options& options)
{
    Session session;
    if (!session.open(options.file, nullptr)) {
        return 1;
    }
    const core::Grid* grid = gridOf(session.model, options);
    if (grid == nullptr) {
        return fail("no table named '" + options.table + "'");
    }
    // encodeDelimited() ends without a line break; pipes expect one.
    std::cout << io::exportDelimited(*grid, delimiterOf(options, '\t'), !options.raw, &session.model.formats()) << '\n';
    if (const core::Status status = session.repository.close(); !status.ok) {
        return fail(status.message);
    }
    return 0;
}

int cmdExport(Options options)
{
    if (options.positional.size() < 3) {
        return usage();
    }
    const std::string format = options.positional[0];
    options.file = options.positional[1];
    options.table = options.positional[2];
    Session session;
    if (!session.open(options.file, nullptr)) {
        return 1;
    }
    const core::Grid* grid = gridOf(session.model, options);
    if (grid == nullptr) {
        return fail("no table named '" + options.table + "'");
    }
    std::string text;
    if (format == "csv") {
        text = io::exportDelimited(*grid, delimiterOf(options, ','), !options.raw, &session.model.formats());
    } else if (format == "json") {
        text = io::exportJson(*grid, !options.raw, &session.model.formats());
        text += '\n';
    } else {
        return usage();
    }
    if (!options.out.empty() && !writeText(options.out, text)) {
        return fail("cannot write " + options.out);
    }
    if (const core::Status status = session.repository.close(); !status.ok) {
        return fail(status.message);
    }
    if (options.out.empty()) {
        std::cout << text << '\n';
    } else {
        std::cout << "wrote " << options.out << '\n';
    }
    return 0;
}

int cmdImport(Options options)
{
    if (options.positional.size() < 3) {
        return usage();
    }
    const std::string format = options.positional[0];
    options.file = options.positional[1];
    const std::string& path = options.positional[2];
    std::string text;
    if (!readText(path, text)) {
        return fail("cannot read " + path);
    }
    Session session;
    if (!session.open(options.file, nullptr)) {
        return 1;
    }
    core::Sheet* sheet = sheetOf(session.model, options);
    if (sheet == nullptr) {
        return fail("no sheet named '" + options.sheet + "'");
    }
    std::string name = options.name;
    if (name.empty()) {
        const std::size_t slash = path.find_last_of("/\\");
        name = path.substr(slash == std::string::npos ? 0 : slash + 1);
        if (const std::size_t dot = name.rfind('.'); dot != std::string::npos) {
            name.resize(dot);
        }
    }
    core::Table* imported = nullptr;
    core::Status status = core::Status::failure("", "unknown format " + format);
    if (format == "csv") {
        io::DelimitedFormat delimitedFormat;
        delimitedFormat.hasHeader = !options.noHeader;
        if (!options.delimiter.empty()) {
            delimitedFormat.separator = delimiterOf(options, ',');
        }
        status = io::importDelimited(session.model, sheet->id, text, delimitedFormat, name, imported);
    } else if (format == "json") {
        status = io::importJson(session.model, sheet->id, text, name, imported);
    }
    if (!status.ok) {
        return fail(status.message);
    }
    // "=…" in a delimited file means a formula, as it does when typed.
    const std::vector<core::CellKey> formulas = session.formulas->promoteTextFormulas(*imported);
    if (!formulas.empty()) {
        (void)session.formulas->recalc(formulas);
        for (const core::CellKey& key : formulas) {
            session.model.noteCell(key.tableId, key.rowId, key.colId);
        }
    }
    if (const core::Status saved = session.repository.saveAll(session.model); !saved.ok) {
        return fail(saved.message);
    }
    if (const core::Status closed = session.repository.close(); !closed.ok) {
        return fail(closed.message);
    }
    std::cout << "imported " << imported->name() << " (" << imported->rowCount() << " x " << imported->colCount() << ")\n";
    return 0;
}

int cmdSql(const Options& options)
{
    if (options.positional.size() < 2) {
        return usage();
    }
    Session session;
    if (!session.open(options.file, nullptr)) {
        return 1;
    }
    if (const core::Status status = session.sql->refreshSchema(session.model); !status.ok) {
        return fail(status.message);
    }
    const sql::SqlRun run = session.sql->run(options.positional[1]);
    if (!run.ok()) {
        std::cerr << "ousia-cli: " << sql::sqlErrorLabel(run.error.kind) << ": " << run.error.message << '\n';
        return 4;
    }
    std::vector<std::vector<std::string>> rows;
    rows.push_back(run.output.columns);
    const core::FormatContext context{0, session.model.settings().defaultCurrency};
    for (const auto& row : run.output.rows) {
        std::vector<std::string> line;
        for (const core::CellValue& value : row) {
            line.push_back(core::ValueFormatter::text(value, core::CellFormat{}, context));
        }
        rows.push_back(std::move(line));
    }
    std::cout << io::encodeDelimited(rows, delimiterOf(options, '\t')) << '\n';
    std::cout << "-- " << run.output.rows.size() << " row(s), " << std::fixed << std::setprecision(1)
              << run.output.elapsedMs << " ms" << (run.output.truncated ? ", truncated" : "") << '\n';
    if (const core::Status status = session.repository.close(); !status.ok) {
        return fail(status.message);
    }
    return 0;
}

int cmdEval(const Options& options)
{
    if (options.positional.size() < 2) {
        return usage();
    }
    Session session;
    if (!session.open(options.file, nullptr)) {
        return 1;
    }
    std::string error;
    const auto value = session.formulas->evaluateExpression(options.positional[1], &error);
    if (!value.has_value()) {
        return fail(error);
    }
    std::cout << core::ValueFormatter::text(*value, core::CellFormat{}) << '\n';
    if (const core::Status status = session.repository.close(); !status.ok) {
        return fail(status.message);
    }
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    if (argc < 2) {
        return usage();
    }
    const std::string_view command = argv[1];
    Options options;
    if (!parseOptions(argc - 2, argv + 2, options)) {
        return fail("unknown or incomplete option");
    }
    if (options.positional.empty() && command != "help") {
        return usage();
    }
    if (options.file.empty() && !options.positional.empty() && command != "help") {
        options.file = options.positional[0];
    }
    if (command == "help") {
        usage();
        return 0;
    }
    if (command == "new") {
        return cmdNew(options);
    }
    if (command == "info") {
        return cmdInfo(options);
    }
    if (command == "tables") {
        return cmdTables(options);
    }
    if (command == "recalc") {
        return cmdRecalc(options);
    }
    if (command == "set") {
        return cmdSet(options);
    }
    if (command == "cells") {
        options.table = options.positional.size() > 1 ? options.positional[1] : std::string{};
        return cmdCells(options);
    }
    if (command == "export") {
        return cmdExport(options);
    }
    if (command == "import") {
        return cmdImport(options);
    }
    if (command == "sql") {
        return cmdSql(options);
    }
    if (command == "eval") {
        return cmdEval(options);
    }
    return usage();
}
