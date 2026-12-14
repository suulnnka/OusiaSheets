// Catch2 tests for the application framework: DocumentSession, CommandStack,
// RecalcCoordinator and SqlQueryRunner (doc 02 sections 4 and 5). The command
// classes of src/app/commands are exercised elsewhere; everything here runs
// through small test-local commands so that the framework is tested alone.

#include <catch2/catch_all.hpp>

#include "app/DocumentSession.h"
#include "app/commands/Commands.h"
#include "app/commands/ObjectCopy.h"

#include "core/model/Document.h"
#include "core/model/Grid.h"
#include "core/model/QueryTable.h"
#include "core/model/Table.h"
#include "core/types/CellValue.h"
#include "core/types/ErrorCode.h"
#include "formula/FormulaEngine.h"
#include "storage/DocumentRepository.h"
#include "storage/SchemaMigrator.h"

#include <QCoreApplication>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <system_error>
#include <unistd.h>
#include <utility>
#include <vector>

using namespace ousia;
using namespace ousia::app;

namespace {

// ---------------------------------------------------------------------------------------------
// infrastructure
// ---------------------------------------------------------------------------------------------

// One application per process, created before the first session.
QCoreApplication& testApplication()
{
    static int argc = 1;
    static char name[] = "ousia-session-tests";
    static char* argv[] = {name, nullptr};
    static QCoreApplication app(argc, argv);
    return app;
}

// A fresh temporary directory per test, removed on scope exit.
class TempDir {
public:
    explicit TempDir(std::string name)
    {
        path_ = "/tmp/ousia-session-tests-" + std::to_string(static_cast<long>(::getpid())) + "/" + std::move(name);
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
        std::filesystem::create_directories(path_, ignored);
    }

    ~TempDir()
    {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }

    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;

    std::filesystem::path file(const std::string& name) const { return path_ / name; }

private:
    std::filesystem::path path_;
};

// Counts what the session announces.
class SessionObserver {
public:
    void attach(DocumentSession& session)
    {
        QObject::connect(&session, &DocumentSession::documentChanged,
            [this](const std::vector<core::DocumentChangeEvent>& events) {
                ++documentChangedCount;
                lastEvents = events;
            });
        QObject::connect(&session, &DocumentSession::undoChanged, [this](bool canUndo, bool canRedo) {
            ++undoChangedCount;
            lastCanUndo = canUndo;
            lastCanRedo = canRedo;
        });
        QObject::connect(&session, &DocumentSession::saveNeededChanged, [this](bool needed) {
            ++saveNeededCount;
            lastSaveNeeded = needed;
        });
        QObject::connect(&session, &DocumentSession::recalculationChanged, [this](bool pending) {
            ++recalculationChangedCount;
            lastPending = pending;
        });
        QObject::connect(&session, &DocumentSession::schemaChanged, [this]() { ++schemaChangedCount; });
        QObject::connect(&session, &DocumentSession::messageRaised, [this](const QString& text) {
            ++messageCount;
            lastMessage = text;
        });
        QObject::connect(&session, &DocumentSession::documentReplaced, [this]() { ++replacedCount; });
        QObject::connect(&session, &DocumentSession::documentAboutToBeReplaced,
            [this]() { ++aboutToBeReplacedCount; });
    }

    int documentChangedCount = 0;
    std::vector<core::DocumentChangeEvent> lastEvents;
    int undoChangedCount = 0;
    bool lastCanUndo = false;
    bool lastCanRedo = false;
    int saveNeededCount = 0;
    bool lastSaveNeeded = false;
    int recalculationChangedCount = 0;
    bool lastPending = false;
    int schemaChangedCount = 0;
    int messageCount = 0;
    QString lastMessage;
    int replacedCount = 0;
    int aboutToBeReplacedCount = 0;
};

struct SessionFixture {
    QCoreApplication& app;
    TempDir dir;
    DocumentSession session;
    SessionObserver observer;

    explicit SessionFixture(std::string name)
        : app(testApplication())
        , dir(std::move(name))
        , session()
    {
        observer.attach(session);
    }

    core::EntityId sheetId() { return session.model().sheets().front().id; }
    // The starter table of a new document.
    core::Table& table() { return *session.model().tableById(session.model().grids().front()->id()); }

    static core::CellKey key(const core::Table& t, int row, int col)
    {
        return {t.id(), t.rowIdAt(row), t.colIdAt(col)};
    }
    static const core::CellValue& value(const core::Table& t, int row, int col) { return t.valueAt(row, col); }

    bool execute(std::unique_ptr<ICommand> command) { return session.execute(std::move(command)); }
};

bool isNumber(const core::CellValue& value, double expected)
{
    return value.type() == core::CellValueType::Number && value.number() == expected;
}

bool isError(const core::CellValue& value, core::ErrorCode code)
{
    return value.isError() && value.errorCode() == code;
}

void pumpRecalculation(DocumentSession& session, int maxPumps = 500)
{
    int pumps = 0;
    while (session.isRecalculating() && pumps < maxPumps) {
        QCoreApplication::processEvents();
        ++pumps;
    }
}

// ---------------------------------------------------------------------------------------------
// test-local commands
// ---------------------------------------------------------------------------------------------

// Replaces the content of one cell with a literal value; mergeable per cell.
class EditValueCommand : public ICommand {
public:
    EditValueCommand(core::CellKey key, core::CellValue value, std::string label = "编辑单元格")
        : key_(key)
        , value_(std::move(value))
        , label_(std::move(label))
    {
    }

    std::string label() const override { return label_; }

    std::uint64_t mergeId() const override
    {
        std::uint64_t id = key_.tableId * 1000003u;
        id = id * 1315423911u ^ key_.rowId;
        id = id * 1315423911u ^ key_.colId;
        return id != 0 ? id : 1;
    }

    bool tryMerge(const ICommand& next) override
    {
        const auto* other = dynamic_cast<const EditValueCommand*>(&next);
        if (other == nullptr || other->key_ != key_) {
            return false;
        }
        value_ = other->value_;
        return true;
    }

    bool execute(CommandContext& ctx, std::string& error) override
    {
        const core::Table* table = ctx.model.tableById(key_.tableId);
        if (table == nullptr || table->rowPos(key_.rowId) < 0 || table->colPos(key_.colId) < 0) {
            error = "单元格不存在";
            return false;
        }
        core::Cell& cell = ctx.model.cellAt(key_.tableId, key_.rowId, key_.colId);
        previous_ = cell;
        cell.value = value_;
        return true;
    }

    void undo(CommandContext& ctx) override
    {
        core::Cell& cell = ctx.model.cellAt(key_.tableId, key_.rowId, key_.colId);
        cell = previous_.value_or(core::Cell{});
    }

private:
    core::CellKey key_;
    core::CellValue value_;
    std::string label_;
    std::optional<core::Cell> previous_;
};

// Gives a column its formula the way the column formula editor does: the
// command compiles the source, and the session recomputes the column.
std::unique_ptr<ICommand> columnFormula(const core::Table& t, int col, std::string source)
{
    return std::make_unique<app::SetColumnFormulaCommand>(core::ColumnKey{t.id(), t.colIdAt(col)}, std::move(source));
}

// Inserts rows above a position.
class InsertRowsTestCommand : public ICommand {
public:
    InsertRowsTestCommand(core::EntityId tableId, int pos, int count)
        : tableId_(tableId)
        , pos_(pos)
        , count_(count)
    {
    }

    std::string label() const override { return "插入 " + std::to_string(count_) + " 行"; }

    bool execute(CommandContext& ctx, std::string& error) override
    {
        inserted_ = ctx.model.insertRows(tableId_, pos_, count_);
        if (static_cast<int>(inserted_.size()) != count_) {
            error = "无法插入行";
            return false;
        }
        return true;
    }

    void undo(CommandContext& ctx) override { ctx.model.removeRows(tableId_, pos_, count_); }

private:
    core::EntityId tableId_;
    int pos_;
    int count_;
    std::vector<core::EntityId> inserted_;
};

// Takes an object off its sheet; undo puts the clone back with the same id.
class RemoveObjectTestCommand : public ICommand {
public:
    explicit RemoveObjectTestCommand(core::EntityId objectId)
        : objectId_(objectId)
    {
    }

    std::string label() const override { return "移除对象"; }

    bool execute(CommandContext& ctx, std::string& error) override
    {
        const core::CanvasObject* object = ctx.model.objectById(objectId_);
        if (object == nullptr) {
            error = "对象不存在";
            return false;
        }
        clone_ = object->clone();
        if (!ctx.model.removeObject(objectId_)) {
            clone_.reset();
            error = "无法移除对象";
            return false;
        }
        return true;
    }

    void undo(CommandContext& ctx) override
    {
        if (clone_ != nullptr) {
            static_cast<void>(ctx.model.addObject(std::move(clone_)));
        }
    }

private:
    core::EntityId objectId_;
    std::unique_ptr<core::CanvasObject> clone_;
};

// Adds a plain table.
class AddTableTestCommand : public ICommand {
public:
    AddTableTestCommand(core::EntityId sheetId, std::string name, int rows, int cols)
        : sheetId_(sheetId)
        , name_(std::move(name))
        , rows_(rows)
        , cols_(cols)
    {
    }

    std::string label() const override { return "添加表格"; }
    core::EntityId tableId() const { return id_; }

    bool execute(CommandContext& ctx, std::string& /*error*/) override
    {
        id_ = ctx.model.addTable(sheetId_, name_, 500.0, 60.0, rows_, cols_).id();
        return true;
    }

    void undo(CommandContext& ctx) override { static_cast<void>(ctx.model.removeObject(id_)); }

private:
    core::EntityId sheetId_;
    std::string name_;
    int rows_;
    int cols_;
    core::EntityId id_ = core::kInvalidId;
};

// Adds a query table and gives it its statement.
class AddQueryTableTestCommand : public ICommand {
public:
    AddQueryTableTestCommand(core::EntityId sheetId, std::string name, std::string sql)
        : sheetId_(sheetId)
        , name_(std::move(name))
        , sql_(std::move(sql))
    {
    }

    std::string label() const override { return "添加查询表"; }
    core::EntityId queryId() const { return id_; }

    bool execute(CommandContext& ctx, std::string& /*error*/) override
    {
        auto queryTable = std::make_unique<core::QueryTable>(ctx.model.allocId(), sheetId_, name_);
        id_ = queryTable->id();
        auto& attached = ctx.model.addObject(std::move(queryTable));
        attached.sqlText = sql_;
        ctx.model.noteObject(id_);
        return true;
    }

    void undo(CommandContext& ctx) override { static_cast<void>(ctx.model.removeObject(id_)); }

private:
    core::EntityId sheetId_;
    std::string name_;
    std::string sql_;
    core::EntityId id_ = core::kInvalidId;
};

// Replaces the script library as a whole.
class SetScriptsTestCommand : public ICommand {
public:
    explicit SetScriptsTestCommand(std::vector<core::CustomFunction> functions)
        : functions_(std::move(functions))
    {
    }

    std::string label() const override { return "替换脚本"; }

    bool execute(CommandContext& ctx, std::string& /*error*/) override
    {
        previous_ = ctx.model.customFunctions();
        ctx.model.setCustomFunctions(functions_);
        return true;
    }

    void undo(CommandContext& ctx) override { ctx.model.setCustomFunctions(previous_); }

private:
    std::vector<core::CustomFunction> functions_;
    std::vector<core::CustomFunction> previous_;
};

// Adds a sheet.
class AddSheetTestCommand : public ICommand {
public:
    explicit AddSheetTestCommand(std::string name)
        : name_(std::move(name))
    {
    }

    std::string label() const override { return "添加工作表"; }
    core::EntityId sheetId() const { return id_; }

    bool execute(CommandContext& ctx, std::string& /*error*/) override
    {
        id_ = ctx.model.addSheet(name_).id;
        return true;
    }

    void undo(CommandContext& ctx) override { static_cast<void>(ctx.model.removeSheet(id_)); }

private:
    std::string name_;
    core::EntityId id_ = core::kInvalidId;
};

class RefusingTestCommand : public ICommand {
public:
    std::string label() const override { return "拒绝的命令"; }
    bool execute(CommandContext& /*ctx*/, std::string& error) override
    {
        error = "测试：拒绝执行";
        return false;
    }
    void undo(CommandContext& /*ctx*/) override { }
};

class NoOpTestCommand : public ICommand {
public:
    std::string label() const override { return "无操作"; }
    bool execute(CommandContext& /*ctx*/, std::string& /*error*/) override { return true; }
    void undo(CommandContext& /*ctx*/) override { }
};

// The query table setup shared by the SQL tests: the starter table carries a
// "数值" column with the body values 10 / 20 / 30, and "汇总" sums it.
core::EntityId addSummingQueryTable(SessionFixture& f)
{
    core::Table& t = f.table();
    REQUIRE(f.execute(std::make_unique<EditValueCommand>(f.key(t, 0, 0), core::CellValue::text("数值"), "编辑表头")));
    REQUIRE(f.execute(std::make_unique<EditValueCommand>(f.key(t, 1, 0), core::CellValue::number(10))));
    REQUIRE(f.execute(std::make_unique<EditValueCommand>(f.key(t, 2, 0), core::CellValue::number(20))));
    REQUIRE(f.execute(std::make_unique<EditValueCommand>(f.key(t, 3, 0), core::CellValue::number(30))));

    AddQueryTableTestCommand* added = nullptr;
    std::unique_ptr<ICommand> command = std::make_unique<AddQueryTableTestCommand>(f.sheetId(), "汇总",
        "SELECT SUM(\"数值\") AS \"合计\" FROM \"概览::表格\"");
    added = static_cast<AddQueryTableTestCommand*>(command.get());
    REQUIRE(f.execute(std::move(command)));
    const core::EntityId queryId = added->queryId();

    const core::QueryTable* query = f.session.model().queryTableById(queryId);
    REQUIRE(query != nullptr);
    REQUIRE(query->lastError.empty());
    REQUIRE(query->result.rows.size() == 1);
    REQUIRE(isNumber(query->result.rows.front().front(), 60));
    return queryId;
}

} // namespace

// ---------------------------------------------------------------------------------------------
// tests
// ---------------------------------------------------------------------------------------------

TEST_CASE("A fresh session is an untitled new document", "[app][session]")
{
    SessionFixture f("fresh");

    CHECK_FALSE(f.session.hasFile());
    CHECK_FALSE(f.session.needsSave());
    CHECK(f.session.path().empty());
    CHECK(f.session.displayTitle() == "未命名");
    CHECK(f.session.model().sheets().size() == 1);
    CHECK(f.session.model().sheets().front().name == "概览");
    REQUIRE(f.session.model().grids().size() == 1);
    CHECK_FALSE(f.session.model().grids().front()->isQueryTable());
    CHECK_FALSE(f.session.canUndo());
    CHECK_FALSE(f.session.canRedo());
    CHECK(f.session.undoLabel().empty());
    CHECK(f.session.redoLabel().empty());
    CHECK(f.session.commands().depth() == 0);
    CHECK(f.session.activeSheet() == f.sheetId()); // resetToNew stores the sheet as active
}

TEST_CASE("A unit of work announces, keeps and reverses its change", "[app][session][undo]")
{
    SessionFixture f("unit");
    core::Table& t = f.table();

    REQUIRE(f.execute(std::make_unique<EditValueCommand>(f.key(t, 1, 0), core::CellValue::number(4))));
    CHECK(f.observer.documentChangedCount == 1);
    REQUIRE(f.observer.lastEvents.size() == 1);
    CHECK(f.observer.lastEvents.front().kind == core::DocumentChangeEvent::Kind::CellsChanged);
    REQUIRE(f.observer.lastEvents.front().cells.size() == 1);
    CHECK(f.observer.lastEvents.front().cells.front() == f.key(t, 1, 0));
    CHECK(isNumber(f.value(t, 1, 0), 4));

    CHECK(f.session.canUndo());
    CHECK(f.session.undoLabel() == "编辑单元格");
    CHECK(f.session.commands().depth() == 1);
    CHECK(f.observer.undoChangedCount == 1);
    CHECK(f.observer.lastCanUndo);
    CHECK_FALSE(f.observer.lastCanRedo);
    CHECK(f.session.needsSave()); // untitled and changed
    CHECK(f.observer.lastSaveNeeded);

    REQUIRE(f.session.undo());
    CHECK(f.value(t, 1, 0).isEmpty());
    CHECK_FALSE(f.session.canUndo());
    CHECK(f.session.canRedo());
    CHECK(f.session.redoLabel() == "编辑单元格");
    CHECK(f.observer.documentChangedCount == 2);
    CHECK(f.observer.undoChangedCount == 2);
    CHECK(f.observer.lastCanUndo == false);

    REQUIRE(f.session.redo());
    CHECK(isNumber(f.value(t, 1, 0), 4));
    CHECK(f.observer.documentChangedCount == 3);
    CHECK(f.observer.undoChangedCount == 3);

    // A command that refuses raises a message, changes nothing and leaves the stack alone.
    REQUIRE_FALSE(f.execute(std::make_unique<RefusingTestCommand>()));
    CHECK(f.observer.messageCount == 1);
    CHECK(f.observer.lastMessage.toStdString() == "测试：拒绝执行");
    CHECK(isNumber(f.value(t, 1, 0), 4));
    CHECK(f.session.commands().depth() == 1);
    CHECK(f.session.canUndo());
    CHECK(f.observer.documentChangedCount == 3);
    CHECK(f.observer.undoChangedCount == 4);

    // A command that reports no event is not kept as an undo step.
    REQUIRE(f.execute(std::make_unique<NoOpTestCommand>()));
    CHECK(f.session.commands().depth() == 1);
    CHECK(f.observer.documentChangedCount == 3);
    CHECK(f.observer.undoChangedCount == 5);
}

TEST_CASE("A filed document persists every change at once", "[app][session][persist]")
{
    SessionFixture f("persist");
    core::Table& t = f.table();
    const auto path = f.dir.file("文稿.ousia");

    REQUIRE(f.execute(std::make_unique<EditValueCommand>(f.key(t, 1, 0), core::CellValue::number(4))));
    CHECK(f.session.needsSave());
    CHECK(f.observer.lastSaveNeeded);

    REQUIRE(f.session.saveAs(path.string()));
    CHECK(f.session.hasFile());
    CHECK_FALSE(f.session.needsSave());
    CHECK(f.observer.saveNeededCount == 2);
    CHECK_FALSE(f.observer.lastSaveNeeded);
    CHECK(f.session.displayTitle() == "文稿.ousia");

    // The edit is already on disk.
    {
        DocumentSession reader;
        REQUIRE(reader.open(path.string()));
        core::Table& disk = *reader.model().tableById(reader.model().grids().front()->id());
        CHECK(isNumber(disk.valueAt(1, 0), 4));
    }

    // A filed document never needs saving: every change is persisted at once.
    // (breakMerge keeps the two edits of the same cell as separate undo steps.)
    f.session.breakMerge();
    REQUIRE(f.execute(std::make_unique<EditValueCommand>(f.key(t, 1, 0), core::CellValue::number(7))));
    CHECK_FALSE(f.session.needsSave());
    CHECK(f.observer.saveNeededCount == 2);
    {
        DocumentSession reader;
        REQUIRE(reader.open(path.string()));
        core::Table& disk = *reader.model().tableById(reader.model().grids().front()->id());
        CHECK(isNumber(disk.valueAt(1, 0), 7));
    }

    // Undo is persisted too.
    REQUIRE(f.session.undo());
    CHECK_FALSE(f.session.needsSave());
    {
        DocumentSession reader;
        REQUIRE(reader.open(path.string()));
        core::Table& disk = *reader.model().tableById(reader.model().grids().front()->id());
        CHECK(isNumber(disk.valueAt(1, 0), 4));
    }
}

TEST_CASE("Copies of tables and sheets keep their own rows in the file", "[app][session][persist][copy]")
{
    SessionFixture f("copies");
    core::Table& t = f.table();
    const auto path = f.dir.file("副本.ousia");
    REQUIRE(f.session.saveAs(path.string()));
    const core::EntityId sheetId = f.session.model().sheets().front().id;
    const std::vector<core::EntityId> rows = t.rowIds();

    // A copy of the table on the same sheet, put there the way a paste does.
    {
        app::CopyIds ids(f.session.model());
        app::ObjectCopy copy = app::copyObject(f.session.model(), t, sheetId, ids);
        const core::EntityId copyId = copy.object->id();
        REQUIRE(f.execute(std::make_unique<app::AddObjectCommand>(std::move(copy.object))));
        REQUIRE(f.session.model().tableById(copyId) != nullptr);
    }
    // And a copy of the whole sheet.
    REQUIRE(f.execute(std::make_unique<app::DuplicateSheetCommand>(sheetId)));
    REQUIRE(f.session.model().sheets().size() == 2);

    // Every table keeps its rows: table_rows.id is a primary key, so a copy
    // that shared its rows with the origin would have overwritten them.
    DocumentSession reader;
    REQUIRE(reader.open(path.string()));
    REQUIRE(reader.model().sheets().size() == 2);
    int tables = 0;
    std::vector<core::EntityId> rowIds;
    for (const core::Sheet& sheet : reader.model().sheets()) {
        for (const auto& object : sheet.objects) {
            if (const auto* table = dynamic_cast<const core::Table*>(object.get())) {
                ++tables;
                REQUIRE(table->rowCount() == static_cast<int>(rows.size()));
                for (const core::EntityId rowId : table->rowIds()) {
                    rowIds.push_back(rowId);
                }
            }
        }
    }
    CHECK(tables == 4); // the starter table and its copy, twice
    CHECK(std::set<core::EntityId>(rowIds.begin(), rowIds.end()).size() == rowIds.size());

    REQUIRE(f.session.undo()); // the sheet copy goes first, the table copy stays
    DocumentSession afterUndo;
    REQUIRE(afterUndo.open(path.string()));
    REQUIRE(afterUndo.model().sheets().size() == 1);
    REQUIRE(f.session.undo());
    DocumentSession afterBoth;
    REQUIRE(afterBoth.open(path.string()));
    int left = 0;
    for (const auto& object : afterBoth.model().sheets().front().objects) {
        if (dynamic_cast<const core::Table*>(object.get()) != nullptr) {
            ++left;
        }
    }
    CHECK(left == 1); // the starter table alone, its rows intact
    CHECK(afterBoth.model().grids().front()->rowCount() == static_cast<int>(rows.size()));
}

TEST_CASE("The coordinator computes and maintains formulas", "[app][session][recalc]")
{
    SessionFixture f("formula");
    core::Table& t = f.table();

    REQUIRE(f.execute(std::make_unique<EditValueCommand>(f.key(t, 0, 0), core::CellValue::number(3))));
    REQUIRE(f.execute(std::make_unique<EditValueCommand>(f.key(t, 1, 0), core::CellValue::number(4))));
    REQUIRE(f.execute(columnFormula(t, 1, "A0 + A1")));
    CHECK(isNumber(f.value(t, 2, 1), 7)); // computed inside the unit of work, without a manual recalc
    CHECK(t.isComputed(2, 1));
    CHECK(t.cols[1].isFormula());

    REQUIRE(f.execute(std::make_unique<EditValueCommand>(f.key(t, 0, 0), core::CellValue::number(10))));
    CHECK(isNumber(f.value(t, 2, 1), 14));

    REQUIRE(f.session.undo());
    CHECK(isNumber(f.value(t, 0, 0), 3));
    CHECK(isNumber(f.value(t, 2, 1), 7));

    // The undo of the formula makes its column a data column again, empty.
    REQUIRE(f.session.undo());
    CHECK_FALSE(t.cols[1].isFormula());
    CHECK(t.valueAt(2, 1).isEmpty());
    REQUIRE(f.session.redo());
    CHECK(isNumber(f.value(t, 2, 1), 7));
    REQUIRE(f.session.undo());
    CHECK(isNumber(f.value(t, 0, 0), 3));
    REQUIRE(f.session.redo());

    // Inserting two rows under the header rewrites the displayed source and
    // keeps the value: the reference follows the row it names. The header
    // row stays where it is, so A0 still reads it.
    REQUIRE(f.execute(std::make_unique<InsertRowsTestCommand>(t.id(), 0, 2)));
    CHECK(t.cols[1].formulaSource == "A0 + A3");
    CHECK(isNumber(f.value(t, 4, 1), 7));
    CHECK(f.session.formulas().renderSource(core::ColumnKey{t.id(), t.colIdAt(1)}) == "A0 + A3");

    // A formula in another table reads the starter table; removing it turns #REF!.
    auto addTable = std::make_unique<AddTableTestCommand>(f.sheetId(), "结果", 3, 2);
    AddTableTestCommand* addTablePtr = addTable.get();
    REQUIRE(f.execute(std::move(addTable)));
    core::Table& other = *f.session.model().tableById(addTablePtr->tableId());
    REQUIRE(f.execute(columnFormula(other, 0, "表格::A3")));
    CHECK(isNumber(f.value(other, 1, 0), 4));

    const core::EntityId starterId = t.id(); // the table dies with the command below
    REQUIRE(f.execute(std::make_unique<RemoveObjectTestCommand>(starterId)));
    CHECK(isError(f.value(other, 1, 0), core::ErrorCode::Ref));
    CHECK(f.session.model().tableById(starterId) == nullptr);
}

TEST_CASE("Opening a file of the old header format migrates it and tells once what changed", "[app][session][migrator]")
{
    TempDir dir("old-format-file"); // not the fixture's directory: that one is wiped on construction
    const std::filesystem::path file = dir.file("旧版.ousia");
    {
        // A file as version 2 of the format wrote it — two header rows over a
        // data row — reached through the format's own migration chain.
        storage::SqliteConnection db;
        REQUIRE(db.open(file, storage::SqliteConnection::OpenMode::ReadWriteCreate).ok);
        REQUIRE(db.exec("CREATE TABLE user_pref(key TEXT PRIMARY KEY, value TEXT)").ok);
        std::string log;
        REQUIRE(storage::SchemaMigrator::prepareTo(db, 2, file.string(), &log).ok);
        REQUIRE(db.exec(
            "INSERT INTO sheets(id, name, order_key, created_at, updated_at) VALUES (1, '概览', 0, 1, 1);"
            "INSERT INTO canvas_objects(id, sheet_id, obj_type, name) VALUES (10, 1, 'table', '预算');"
            "INSERT INTO tables(object_id, header_rows) VALUES (10, 2);"
            "INSERT INTO table_rows(id, table_id, order_key) VALUES (100, 10, 0), (101, 10, 65536), (102, 10, 131072);"
            "INSERT INTO table_cols(id, table_id, order_key) VALUES (200, 10, 0), (201, 10, 65536);"
            "INSERT INTO cells(table_id, row_id, col_id, value_type, raw_text) VALUES"
            " (10, 100, 200, 2, '旧'), (10, 101, 200, 2, '数量'), (10, 101, 201, 2, '单价');"
            "INSERT INTO cells(table_id, row_id, col_id, value_type, num_value) VALUES (10, 102, 200, 1, 3.0);").ok);
        db.close();
        std::filesystem::remove(file.string() + ".bak");
    }

    SessionFixture f("migration-notice");
    std::string openError;
    const bool opened = f.session.open(file.string(), &openError);
    INFO("open failed: " << openError);
    REQUIRE(opened);
    const core::Table* table = f.session.model().tableById(10);
    REQUIRE(table != nullptr);
    // The row that named the columns is the header row now, row 0; the header
    // row above it is a data row under it, and nothing was lost.
    CHECK(table->rowCount() == 3);
    CHECK(table->columnTitle(0) == "数量");
    CHECK(table->columnTitle(1) == "单价");
    CHECK(table->valueAt(1, 0).text() == "旧");
    CHECK(table->valueAt(2, 0).number() == 3.0);

    // Said once, with what became of the header rows; then the note is gone.
    CHECK(f.observer.messageCount == 1);
    CHECK(f.observer.lastMessage.contains(QString::fromUtf8("固定一行标题行")));
    CHECK(f.observer.lastMessage.contains(QString::fromUtf8("1 行标题行已改为数据行")));
    CHECK_FALSE(f.observer.lastMessage.contains(QString::fromUtf8("补上了一行空标题行")));

    DocumentSession again;
    SessionObserver observer;
    observer.attach(again);
    REQUIRE(again.open(file.string()));
    CHECK(observer.messageCount == 0);
}

TEST_CASE("Script modules load, break and heal formulas", "[app][session][scripts]")
{
    SessionFixture f("scripts");
    core::Table& t = f.table();

    core::CustomFunction module;
    module.name = "工具";
    module.code = "export function twice(x) { return x * 2; }\n";

    REQUIRE(f.execute(std::make_unique<SetScriptsTestCommand>(std::vector<core::CustomFunction>{module})));
    CHECK(f.observer.messageCount == 0);

    REQUIRE(f.execute(std::make_unique<EditValueCommand>(f.key(t, 0, 0), core::CellValue::number(21))));
    REQUIRE(f.execute(columnFormula(t, 1, "twice(A0)")));
    CHECK(isNumber(f.value(t, 1, 1), 42)); // every data row of column B; the header row is not one

    // A module that does not compile is reported once and its caller turns #NAME!.
    core::CustomFunction broken = module;
    broken.code = "export function twice( {\n";
    REQUIRE(f.execute(std::make_unique<SetScriptsTestCommand>(std::vector<core::CustomFunction>{broken})));
    CHECK(f.observer.messageCount == 1);
    CHECK(f.observer.lastMessage.startsWith("脚本模块加载失败："));
    CHECK(isError(f.value(t, 1, 1), core::ErrorCode::Name));

    // Replacing the module recomputes the caller.
    REQUIRE(f.execute(std::make_unique<SetScriptsTestCommand>(std::vector<core::CustomFunction>{module})));
    CHECK(f.observer.messageCount == 1);
    CHECK(isNumber(f.value(t, 1, 1), 42));

    // Undo puts the broken library back and the formula fails again.
    REQUIRE(f.session.undo());
    CHECK(isError(f.value(t, 1, 1), core::ErrorCode::Name));
}

TEST_CASE("Query tables aggregate through the SQL engine", "[app][session][sql]")
{
    SessionFixture f("query");
    core::Table& t = f.table();
    const core::EntityId queryId = addSummingQueryTable(f);

    // A formula in another table reads the query result and follows it.
    auto addTable = std::make_unique<AddTableTestCommand>(f.sheetId(), "结果", 3, 2);
    AddTableTestCommand* addTablePtr = addTable.get();
    REQUIRE(f.execute(std::move(addTable)));
    core::Table& other = *f.session.model().tableById(addTablePtr->tableId());
    REQUIRE(f.execute(columnFormula(other, 0, "汇总::A1"))); // row 0 of a query table is its header row
    CHECK(isNumber(f.value(other, 1, 0), 60));

    // Editing a source cell refreshes the query table and its reader.
    REQUIRE(f.execute(std::make_unique<EditValueCommand>(f.key(t, 1, 0), core::CellValue::number(15))));
    const core::QueryTable* query = f.session.model().queryTableById(queryId);
    REQUIRE(query != nullptr);
    CHECK(query->lastError.empty());
    REQUIRE(query->result.rows.size() == 1);
    CHECK(isNumber(query->result.rows.front().front(), 65));
    CHECK(isNumber(f.value(other, 1, 0), 65));

    // A reader inside the table the statement reads can never settle: the
    // moment it joins the graph the whole loop is marked and the query table
    // shows #SQL_CYCLE!, while its reader holds the cycle error.
    REQUIRE(f.execute(columnFormula(t, 1, "汇总::A1")));
    CHECK(query->lastError == "#SQL_CYCLE!");
    CHECK(query->result.empty());
    CHECK(isError(f.value(t, 1, 1), core::ErrorCode::Cycle));
}

TEST_CASE("Deferred recalculation runs in slices", "[app][session][recalc][slice]")
{
    SessionFixture f("slice");
    core::Table& t = f.table();
    f.session.setRecalcBudget(std::chrono::milliseconds{0});

    REQUIRE(f.execute(std::make_unique<EditValueCommand>(f.key(t, 0, 0), core::CellValue::number(3))));
    REQUIRE(f.execute(std::make_unique<EditValueCommand>(f.key(t, 1, 0), core::CellValue::number(4))));
    REQUIRE(f.session.saveAs(f.dir.file("切片.ousia").string()));

    REQUIRE(f.execute(columnFormula(t, 1, "A0 + A1")));
    CHECK(f.value(t, 2, 1).isEmpty()); // a zero budget defers every node
    CHECK(f.session.isRecalculating());
    CHECK(f.observer.recalculationChangedCount == 1);
    CHECK(f.observer.lastPending);

    const int announcedBefore = f.observer.documentChangedCount;
    pumpRecalculation(f.session);
    REQUIRE_FALSE(f.session.isRecalculating());
    CHECK(isNumber(f.value(t, 2, 1), 7));
    CHECK(f.observer.documentChangedCount > announcedBefore); // the slice was announced
    CHECK(f.observer.recalculationChangedCount == 2);
    CHECK_FALSE(f.observer.lastPending);

    // The slice's events were persisted.
    {
        storage::SqliteDocumentRepository disk;
        core::DocumentModel diskModel;
        REQUIRE(disk.open(f.dir.file("切片.ousia"), diskModel).ok);
        const auto* diskTable = dynamic_cast<const core::Table*>(diskModel.grids().front());
        REQUIRE(diskTable != nullptr);
        CHECK(isNumber(diskTable->valueAt(2, 1), 7)); // the result, stored with the document
        REQUIRE(diskTable->cols[1].isFormula());
    }

    // Cancelling keeps the stale value and drops the waiting work.
    REQUIRE(f.execute(std::make_unique<EditValueCommand>(f.key(t, 0, 0), core::CellValue::number(10))));
    CHECK(f.session.isRecalculating());
    CHECK(isNumber(f.value(t, 2, 1), 7)); // still the previous result
    f.session.cancelRecalculation();
    CHECK_FALSE(f.session.isRecalculating());
    CHECK(isNumber(f.value(t, 2, 1), 7));
    CHECK_FALSE(f.observer.lastPending);
}

TEST_CASE("View state persists without undo steps and reload re-reads the file", "[app][session][view]")
{
    SessionFixture f("view");
    const auto path = f.dir.file("视图.ousia");

    std::string error;
    REQUIRE_FALSE(f.session.save(&error));
    CHECK(error == "文稿还没有文件，请使用“存储为…”");
    CHECK(f.observer.messageCount == 1);

    core::Table& t = f.table();
    REQUIRE(f.execute(std::make_unique<EditValueCommand>(f.key(t, 1, 0), core::CellValue::number(4))));
    REQUIRE(f.session.saveAs(path.string()));

    auto addSheet = std::make_unique<AddSheetTestCommand>("第二页");
    AddSheetTestCommand* addSheetPtr = addSheet.get();
    REQUIRE(f.execute(std::move(addSheet)));
    const core::EntityId secondSheet = addSheetPtr->sheetId();
    const std::size_t depthBefore = f.session.commands().depth();

    f.session.setActiveSheet(secondSheet);
    CHECK(f.session.activeSheet() == secondSheet);
    f.session.storeSheetView(secondSheet, 1.5, 12.0, 34.0);
    CHECK(f.session.commands().depth() == depthBefore); // never an undo step
    CHECK_FALSE(f.session.needsSave());

    {
        DocumentSession reader;
        REQUIRE(reader.open(path.string()));
        CHECK(reader.model().settings().activeSheetId == secondSheet);
        const core::Sheet* sheet = reader.model().sheetById(secondSheet);
        REQUIRE(sheet != nullptr);
        CHECK(sheet->zoom == 1.5);
        CHECK(sheet->scrollX == 12.0);
        CHECK(sheet->scrollY == 34.0);
    }

    REQUIRE(f.session.reload());
    CHECK_FALSE(f.session.canUndo()); // the undo stack was dropped
    CHECK(f.session.commands().depth() == 0);
    CHECK(f.session.activeSheet() == secondSheet);
    const core::Sheet* sheet = f.session.model().sheetById(secondSheet);
    REQUIRE(sheet != nullptr);
    CHECK(sheet->zoom == 1.5);
    CHECK(isNumber(f.session.model().tableById(f.session.model().grids().front()->id())->valueAt(1, 0), 4));
}

TEST_CASE("Mergeable edits fold into one undo step and a failed commit rolls back", "[app][session][undo]")
{
    SessionFixture f("merge");
    core::Table& t = f.table();
    const core::CellKey cellKey = f.key(t, 1, 0);

    REQUIRE(f.execute(std::make_unique<EditValueCommand>(cellKey, core::CellValue::number(1))));
    REQUIRE(f.execute(std::make_unique<EditValueCommand>(cellKey, core::CellValue::number(2))));
    CHECK(f.session.commands().depth() == 1); // folded
    CHECK(isNumber(f.value(t, 1, 0), 2));

    REQUIRE(f.session.undo());
    CHECK(f.value(t, 1, 0).isEmpty()); // one step takes both edits back
    REQUIRE(f.session.redo());
    CHECK(isNumber(f.value(t, 1, 0), 2));

    f.session.breakMerge();
    REQUIRE(f.execute(std::make_unique<EditValueCommand>(cellKey, core::CellValue::number(3))));
    CHECK(f.session.commands().depth() == 2); // a separate step
    REQUIRE(f.session.undo());
    CHECK(isNumber(f.value(t, 1, 0), 2));
    REQUIRE(f.session.undo());
    CHECK(f.value(t, 1, 0).isEmpty());

    // A failing commit hook rolls the command back: the model never moved.
    core::DocumentModel model;
    model.resetToNew();
    formula::FormulaEngine engine(model);
    storage::SqliteDocumentRepository repository; // closed: commands must not depend on it
    CommandContext context{model, engine, repository, {}};
    CommandStack stack(context, [](CommandContext&) { return core::Status::failure("commit", "存储失败"); });

    core::Table& rollbackTable = *model.tableById(model.grids().front()->id());
    const core::CellKey rollbackKey{rollbackTable.id(), rollbackTable.rowIdAt(1), rollbackTable.colIdAt(0)};
    std::string stackError;
    REQUIRE_FALSE(stack.pushAndExecute(std::make_unique<EditValueCommand>(rollbackKey, core::CellValue::number(9)), &stackError));
    CHECK(stackError == "commit: 存储失败");
    CHECK(stack.depth() == 0);
    CHECK_FALSE(stack.canUndo());
    CHECK(model.cellAt(rollbackKey.tableId, rollbackKey.rowId, rollbackKey.colId).value.isEmpty());
}

TEST_CASE("refreshSqlSchema rebuilds the schema on demand", "[app][session][sql]")
{
    SessionFixture f("sqlschema");

    const core::Status forced = f.session.refreshSqlSchema(true);
    REQUIRE(forced.ok);
    CHECK(f.observer.schemaChangedCount == 1);

    // Nothing changed since: the non-forced call has nothing to do.
    const core::Status idle = f.session.refreshSqlSchema();
    REQUIRE(idle.ok);
    CHECK(f.observer.schemaChangedCount == 1);

    // A structural change marks the schema dirty again.
    REQUIRE(f.execute(std::make_unique<AddTableTestCommand>(f.sheetId(), "补充", 2, 2)));
    const core::Status changed = f.session.refreshSqlSchema();
    REQUIRE(changed.ok);
    CHECK(f.observer.schemaChangedCount == 2);
    bool found = false;
    for (const sql::TableInfo& info : f.session.sql().tables()) {
        found = found || info.name == "补充";
    }
    CHECK(found);
}

TEST_CASE("refreshQueryTable runs one statement now", "[app][session][sql]")
{
    SessionFixture f("refreshquery");
    core::Table& t = f.table();
    REQUIRE(f.session.saveAs(f.dir.file("刷新.ousia").string()));
    const core::EntityId queryId = addSummingQueryTable(f);

    // An edit outside any command leaves the query stale until it is refreshed.
    f.session.model().cellAtPos(t.id(), 1, 0).value = core::CellValue::number(100);
    CHECK(isNumber(f.session.model().queryTableById(queryId)->result.rows.front().front(), 60));

    const int announcedBefore = f.observer.documentChangedCount;
    f.session.refreshQueryTable(queryId);
    const core::QueryTable* query = f.session.model().queryTableById(queryId);
    REQUIRE(query != nullptr);
    CHECK(query->lastError.empty());
    REQUIRE(query->result.rows.size() == 1);
    CHECK(isNumber(query->result.rows.front().front(), 150));
    CHECK(f.observer.documentChangedCount > announcedBefore); // edit and result were announced

    // The outside edit and the fresh result reached the file.
    storage::SqliteDocumentRepository disk;
    core::DocumentModel diskModel;
    REQUIRE(disk.open(f.dir.file("刷新.ousia"), diskModel).ok);
    const auto* diskTable = dynamic_cast<const core::Table*>(diskModel.grids().front());
    REQUIRE(diskTable != nullptr);
    CHECK(isNumber(diskTable->valueAt(1, 0), 100));
    const auto* diskQuery = dynamic_cast<const core::QueryTable*>(diskModel.queryTableById(queryId));
    REQUIRE(diskQuery != nullptr);
    REQUIRE(diskQuery->result.rows.size() == 1);
    CHECK(isNumber(diskQuery->result.rows.front().front(), 150));

    // An unknown id is ignored.
    f.session.refreshQueryTable(core::kInvalidId);
}

TEST_CASE("Media is content-addressed and survives becoming a file", "[app][session][media]")
{
    SessionFixture f("media");
    const std::string bytes = "PNG原始字节";
    const std::string otherBytes = "JPEG原始字节";

    // Untitled: the media waits in memory under its content hash.
    const std::string sha = f.session.storeMedia("image/png", bytes, 4, 3);
    CHECK(sha.size() == 64);
    CHECK(f.session.mediaBytes(sha) == bytes);
    CHECK(f.session.mediaBytes("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef").empty());

    // saveAs flushes the waiting media into the file; the hash still resolves.
    REQUIRE(f.session.saveAs(f.dir.file("媒体.ousia").string()));
    CHECK(f.session.mediaBytes(sha) == bytes);
    CHECK(f.session.storeMedia("image/jpeg", otherBytes, 8, 6) != sha);

    DocumentSession reader;
    REQUIRE(reader.open(f.dir.file("媒体.ousia").string()));
    CHECK(reader.mediaBytes(sha) == bytes);
    CHECK(reader.mediaBytes(f.session.storeMedia("image/jpeg", otherBytes, 8, 6)) == otherBytes);

    // Opening another document drops the pending media of the untitled one.
    DocumentSession second;
    const std::string lostSha = second.storeMedia("image/png", "会丢失的字节", 1, 1);
    CHECK(second.mediaBytes(lostSha) == "会丢失的字节");
    REQUIRE(second.open(f.dir.file("媒体.ousia").string()));
    CHECK(second.mediaBytes(lostSha).empty());
}

TEST_CASE("adoptExternalChanges takes in changes made outside commands", "[app][session]")
{
    SessionFixture f("external");
    core::Table& t = f.table();

    REQUIRE(f.execute(std::make_unique<EditValueCommand>(f.key(t, 0, 1), core::CellValue::number(7))));
    REQUIRE(f.session.newDocument());
    CHECK_FALSE(f.session.needsSave());
    CHECK_FALSE(f.session.canUndo());

    // The import-style change happens directly on the model, outside any command.
    core::Table& fresh = f.table();
    fresh.cellOrCreate(fresh.rowIdAt(1), fresh.colIdAt(0)).value = core::CellValue::number(9);
    f.session.adoptExternalChanges();

    CHECK(f.session.needsSave()); // untitled and changed
    CHECK(f.observer.lastSaveNeeded);
    CHECK_FALSE(f.session.canUndo()); // nothing below it may be undone
    CHECK(f.observer.undoChangedCount > 0);
    CHECK(f.observer.lastCanUndo == false);
    CHECK(f.observer.replacedCount > 0);
    CHECK(isNumber(f.value(fresh, 1, 0), 9));

    // Saving writes the adopted state as a whole.
    const auto path = f.dir.file("导入.ousia");
    REQUIRE(f.session.saveAs(path.string()));
    DocumentSession reader;
    REQUIRE(reader.open(path.string()));
    core::Table& disk = *reader.model().tableById(reader.model().grids().front()->id());
    CHECK(isNumber(disk.valueAt(1, 0), 9));
}
