// ousia-cli: the headless tool (doc 02 section 1): recalculates, converts and
// inspects .ousia documents without the user interface, so that the kernel
// libraries can be driven from scripts and other programs.
//
//   ousia-cli new        <file.ousia>
//   ousia-cli info       <file.ousia>
//   ousia-cli tables     <file.ousia>
//   ousia-cli recalc     <file.ousia>
//   ousia-cli set        <file.ousia> <table> <cell> <value> [<cell> <value> ...] [--sheet <sheet>]
//   ousia-cli formula    <file.ousia> <table> <column> "=..." [--sheet <sheet>]
//   ousia-cli formula    <file.ousia> <table> <column> --clear [--sheet <sheet>]
//   ousia-cli cells      <file.ousia> <table> [--sheet <sheet>] [--raw] [--delimiter <c>]
//   ousia-cli export     csv|json <file.ousia> <table> [--out <path>] [--sheet <sheet>] [--raw] [--delimiter <c>]
//   ousia-cli import     csv|json <file.ousia> <path> [--sheet <sheet>] [--name <table>] [--no-header] [--delimiter <c>]
//   ousia-cli sql        <file.ousia> "<SELECT ...>"
//   ousia-cli eval       <file.ousia> "<expression>"
//
// A value is read like text typed into a cell (number, date, boolean, text).
// A cell is named by its column letter and its row number: the header row of
// a table is row 0, its data rows are counted from 1.
// A formula is a property of a column (doc 04 section 2.1): "formula" gives
// one to a column, named by its letter or its header title, and it is computed
// for every data row of that column.

#include "core/model/Document.h"
#include "core/model/QueryTable.h"
#include "core/model/Table.h"
#include "core/types/CellFormat.h"
#include "core/util/ColumnLabel.h"
#include "core/util/Text.h"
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
    bool clear = false; // formula <...> --clear
    std::vector<std::string> positional;
};

int usage()
{
    std::cout << "usage: ousia-cli <command> ...\n"
                 "  new    <file.ousia>                    create an empty document\n"
                 "  info   <file.ousia>                    sheets, tables and cell counts\n"
                 "  tables <file.ousia>                    list tables, query tables and formula columns\n"
                 "  recalc <file.ousia>                    recompute every formula column and query table\n"
                 "  set    <file.ousia> <table> <cell> <value> [...]   cell like B3 (row 0 is the header row); a value, never a formula\n"
                 "  formula <file.ousia> <table> <column> \"=...\"       the formula of a column (B, or its title),\n"
                 "                                                 computed for every data row of that column\n"
                 "  formula <file.ousia> <table> <column> --clear       turn the column back into a data column\n"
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
        } else if (arg == "--clear") {
            options.clear = true;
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

// "B3" -> { row 3, column 2 }. A row's number is its position in the table:
// the header row is 0 ("B0" names a column's title), the data rows are
// counted from 1.
std::optional<std::pair<int, int>> parseAddress(std::string_view text)
{
    int column = 0;
    std::size_t i = 0;
    for (; i < text.size() && std::isalpha(static_cast<unsigned char>(text[i])); ++i) {
        column = column * 26 + (std::toupper(static_cast<unsigned char>(text[i])) - 'A' + 1);
    }
    int row = 0;
    for (; i < text.size() && std::isdigit(static_cast<unsigned char>(text[i])); ++i) {
        row = row * 10 + (text[i] - '0');
    }
    if (i != text.size() || column == 0) {
        return std::nullopt;
    }
    return std::pair<int, int>{row, column - 1};
}

// "D" -> column 3; nullopt for anything that is not a column letter.
std::optional<int> parseColumn(std::string_view text)
{
    int column = 0;
    for (const char c : text) {
        if (!std::isalpha(static_cast<unsigned char>(c))) {
            return std::nullopt;
        }
        column = column * 26 + (std::toupper(static_cast<unsigned char>(c)) - 'A' + 1);
    }
    return column > 0 ? std::optional<int>(column - 1) : std::nullopt;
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
                  << "  " << grid->rowCount() << " x " << grid->colCount();
        // The formula columns, by letter and header title.
        std::string formulas;
        for (int col = 0; col < grid->colCount(); ++col) {
            if (!grid->isFormulaColumn(col)) {
                continue;
            }
            formulas += formulas.empty() ? "" : ", ";
            formulas += core::columnLabel(col);
            if (const auto* table = dynamic_cast<const core::Table*>(grid)) {
                const std::string title = table->columnTitle(col);
                if (!title.empty()) {
                    formulas += "(" + title + ")";
                }
            }
        }
        if (!formulas.empty()) {
            std::cout << "  formulas: " << formulas;
        }
        std::cout << '\n';
    }
    if (const core::Status status = session.repository.close(); !status.ok) {
        return fail(status.message);
    }
    return 0;
}

// Writes the recalculated values of the formula columns to the file.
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
        // The data rows of a formula column show what its formula computes.
        if (table->isComputed(row, col)) {
            return fail(options.positional[i] + " is computed by the formula of column " + std::string(core::columnLabel(col))
                + "; change that formula with: ousia-cli formula");
        }
        const std::string& text = options.positional[i + 1];
        const core::CellKey key{table->id(), table->rowIdAt(row), table->colIdAt(col)};
        core::Cell& cell = table->cellOrCreate(key.rowId, key.colId);
        const core::CellFormat* format = session.model.formats().find(cell.formatId);
        cell.value = core::parseCellInput(text, format != nullptr ? *format : core::CellFormat{}).value;
        if (cell.isBlank()) {
            table->pruneCell(key.rowId, key.colId);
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

// The formula of one column: set, or cleared with --clear. The column is
// named by its letter (D) or by its header title (doc 04 section 2.2); the
// formula is computed for every data row of the column.
int cmdFormula(Options options)
{
    if (options.positional.size() < 3 || (!options.clear && options.positional.size() < 4)
        || (options.clear && options.positional.size() > 3)) {
        return usage();
    }
    options.file = options.positional[0];
    options.table = options.positional[1];
    const std::string& spec = options.positional[2];
    Session session;
    if (!session.open(options.file, nullptr)) {
        return 1;
    }
    core::Grid* grid = gridOf(session.model, options);
    auto* table = dynamic_cast<core::Table*>(grid);
    if (table == nullptr) {
        return fail("no editable table named '" + options.table + "'");
    }
    // A column letter wins over a title that happens to be letters ("B").
    int col = -1;
    if (const auto letter = parseColumn(spec); letter.has_value() && *letter < table->colCount()) {
        col = *letter;
    } else if (const EntityId byTitle = table->columnByTitle(spec); byTitle != core::kInvalidId) {
        col = table->colPos(byTitle);
    }
    if (col < 0) {
        return fail("'" + spec + "' is not a column of '" + options.table
            + "': name it by its letter (D) or by its header title");
    }
    const core::ColumnKey column{table->id(), table->colIdAt(col)};
    const std::string name = std::string(core::columnLabel(col)) + "(" + table->columnTitle(col) + ")";

    if (options.clear) {
        if (!table->isFormulaColumn(col)) {
            return fail("column " + name + " has no formula");
        }
        session.formulas->clearColumnFormula(column);
    } else {
        // The "=" of a cell's formula is optional on the command line.
        std::string source = core::trimCopy(options.positional[3]);
        if (source.starts_with('=')) {
            source = core::trimCopy(source.substr(1));
        }
        if (source.empty()) {
            return fail("the formula is empty; --clear turns the column back into a data column");
        }
        std::string error;
        const formula::CompileResult checked
            = session.formulas->compile(formula::Location{table->id(), table->firstBodyRow(), col}, source);
        if (!checked.ok) {
            return fail("in the formula of column " + name + ": " + checked.error);
        }
        // Whatever the data rows held, the formula replaces.
        session.model.noteCells(table->id(), table->clearColumnValues(column.colId));
        (void)session.formulas->setColumnFormula(column, source, &error);
    }

    const formula::RecalcReport report = session.formulas->recalcAll();
    persistFormulaResults(session, report);
    if (const core::Status status = session.repository.saveAll(session.model); !status.ok) {
        return fail(status.message);
    }
    if (const core::Status status = session.repository.close(); !status.ok) {
        return fail(status.message);
    }
    std::cout << "column " << name << " of " << table->name() << (options.clear ? ": formula cleared\n" : ": formula set\n");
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
    // Imported files carry values: a formula belongs to a column and is set
    // with "formula" (doc 01 section 7), so "=..." in a file stays the text it is.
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
    if (command == "formula") {
        return cmdFormula(options);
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
