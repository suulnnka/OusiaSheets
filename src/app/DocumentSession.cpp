#include "app/DocumentSession.h"

#include "core/crypto/Sha256.h"
#include "formula/graph/DependencyGraph.h"

#include <map>
#include <unordered_map>
#include <utility>

namespace ousia::app {

namespace {

// Media of an untitled document, waiting until it gets a file. The header has
// no member for it, so the entries live here, keyed by session; the destructor
// drops the session's share.
struct PendingMedia {
    std::string mimeType;
    std::string bytes;
    int width = 0;
    int height = 0;
};

std::unordered_map<const DocumentSession*, std::map<std::string, PendingMedia>>& pendingMedia()
{
    static std::unordered_map<const DocumentSession*, std::map<std::string, PendingMedia>> pending;
    return pending;
}

} // namespace

DocumentSession::DocumentSession(QObject* parent)
    : QObject(parent)
    , formulas_(std::make_unique<formula::FormulaEngine>(model_))
    , sql_(std::make_unique<sql::SqlQueryEngine>())
    , runner_(std::make_unique<SqlQueryRunner>(*sql_, model_))
    , coordinator_(std::make_unique<RecalcCoordinator>(model_, *formulas_,
          *static_cast<RecalcCoordinator::Listener*>(this)))
    , context_{model_, *formulas_, repository_, {}}
    , commands_(std::make_unique<CommandStack>(context_, [this](CommandContext& ctx) { return commit(ctx); }))
    , sliceTimer_(new QTimer(this))
{
    model_.setEventSink(this);
    formulas_->setQueryRunner(runner_.get());
    runner_->setStaleCheck([this] { return coordinator_->schemaDirty(); });
    sliceTimer_->setSingleShot(true);
    sliceTimer_->setInterval(0);
    connect(sliceTimer_, &QTimer::timeout, this, &DocumentSession::onSliceTimer);

    model_.resetToNew();
    finishDocumentLoad();
}

DocumentSession::~DocumentSession()
{
    // Commands reference the context, so the stack goes first; then the
    // engines that sit inside the context and the coordinator; the model,
    // declared first, is destroyed last.
    if (sliceTimer_ != nullptr) {
        sliceTimer_->stop();
        delete sliceTimer_;
        sliceTimer_ = nullptr;
    }
    commands_.reset();
    coordinator_.reset();
    runner_.reset();
    sql_.reset();
    formulas_.reset();
    if (repository_.isOpen()) {
        static_cast<void>(repository_.close());
    }
    pendingMedia().erase(this);
    model_.setEventSink(nullptr);
}

// ---------------------------------------------------------------------------------------------
// change plumbing
// ---------------------------------------------------------------------------------------------

void DocumentSession::record(const core::DocumentChangeEvent& event)
{
    if (sink_ != nullptr) {
        sink_->push_back(event);
    }
}

core::Status DocumentSession::commit(CommandContext& ctx)
{
    coordinator_->process(ctx.events);
    if (!repository_.isOpen()) {
        return core::Status::success(); // untitled document: nothing to write yet
    }
    return repository_.persist(model_, ctx.events);
}

core::Status DocumentSession::persistAndAnnounce(std::vector<core::DocumentChangeEvent>& events)
{
    if (events.empty()) {
        return core::Status::success();
    }
    core::Status status = core::Status::success();
    if (repository_.isOpen()) {
        status = repository_.persist(model_, events);
        if (!status.ok) {
            emit messageRaised(QString::fromStdString(status.message));
        }
    }
    announce(events);
    return status;
}

// Hands *events* to the views, and rebuilds the SQL schema once the change
// that dirtied it is through: the workbench's tree then shows the structure
// as it is now.
void DocumentSession::announce(std::vector<core::DocumentChangeEvent>& events)
{
    if (events.empty()) {
        return;
    }
    emit documentChanged(events);
    events.clear();
    if (coordinator_->schemaDirty()) {
        static_cast<void>(refreshSqlSchema());
    }
}

void DocumentSession::finishDocumentLoad()
{
    // The DocumentReloaded event of the load must never reach persist().
    sliceEvents_.clear();
    formulas_->rebuildAll();
    // The text of a column formula names rows by their number, and an older
    // file counts them differently: the text is written again from the stored
    // references, whatever file it was.
    formulas_->refreshSources();
    const std::vector<std::string> errors = formulas_->loadCustomFunctions();
    if (!errors.empty()) {
        scriptErrors(errors);
    }
    coordinator_->documentReplaced();
    runner_->markSchemaDirty();
    static_cast<void>(refreshSqlSchema(true));

    const core::DocumentSettings settings = model_.settings();
    coordinator_->setAutoRecalc(settings.autoRecalc);
    formulas_->settings().jsTimeoutMs = settings.jsTimeoutMs;
    if (settings.autoRecalc) {
        recalculateAll();
    }
    reportConvertedFormulas();
}

// Opening a file of an older format tells the user once what the migration
// did (doc 03 section 9); the notes the migrations left are shown and dropped.
// A file of version 1 held its formulas in single cells: they became the
// values they last computed. A file of version 2 had header bands of any size
// and header columns: every table got its one fixed header row.
void DocumentSession::reportConvertedFormulas()
{
    static constexpr const char* kFormulas = "migrated_cell_formulas";
    static constexpr const char* kHeader = "migrated_table_header";
    const std::string formulas = model_.meta(kFormulas);
    const std::string header = model_.meta(kHeader);
    if (formulas.empty() && header.empty()) {
        return;
    }

    std::string message;
    if (!formulas.empty()) {
        message = "文稿已从旧版格式升级：原来的 " + formulas + " 个单格公式已转换为静态数值，不再自动计算；需要计算的列请设置列公式。";
    }
    if (!header.empty()) {
        // What the v2 -> v3 migration noted: tables that received a header
        // row, and header rows that became data rows.
        std::int64_t added = 0;
        std::int64_t converted = 0;
        if (const auto noted = core::Json::parse(header); noted.has_value() && noted->isObject()) {
            added = (*noted)["addedHeaders"].toInt();
            converted = (*noted)["convertedRows"].toInt();
        }
        if (!message.empty()) {
            message += "\n";
        }
        message += "文稿已从旧版格式升级：每张表格现在固定一行标题行（第 0 行），不再有标题列，数据行从 1 开始编号。";
        if (converted > 0) {
            message += "原来多出的 " + std::to_string(converted) + " 行标题行已改为数据行。";
        }
        if (added > 0) {
            message += std::to_string(added) + " 张没有标题行的表格补上了一行空标题行。";
        }
    }

    std::vector<core::DocumentChangeEvent> events;
    sink_ = &events;
    model_.setMeta(kFormulas, "");
    model_.setMeta(kHeader, "");
    sink_ = &sliceEvents_;
    static_cast<void>(persistAndAnnounce(events));
    if (!message.empty()) {
        emit messageRaised(QString::fromStdString(message));
    }
}

// ---------------------------------------------------------------------------------------------
// units of work
// ---------------------------------------------------------------------------------------------

bool DocumentSession::execute(std::unique_ptr<ICommand> command)
{
    if (command == nullptr) {
        return false;
    }
    std::string error;
    sink_ = &context_.events;
    const bool kept = commands_->pushAndExecute(std::move(command), &error);
    sink_ = &sliceEvents_;

    const bool changedSomething = kept && !context_.events.empty();
    announce(context_.events);
    if (changedSomething && !hasFile() && !dirty_) {
        dirty_ = true; // a filed document is persisted at once, only this one can need saving
        emit saveNeededChanged(true);
    }
    emit undoChanged(commands_->canUndo(), commands_->canRedo());
    if (!kept) {
        emit messageRaised(QString::fromStdString(error));
        return false;
    }
    return true;
}

bool DocumentSession::undo()
{
    std::string error;
    sink_ = &context_.events;
    const bool kept = commands_->undo(&error);
    sink_ = &sliceEvents_;

    const bool changedSomething = kept && !context_.events.empty();
    announce(context_.events);
    if (changedSomething && !hasFile() && !dirty_) {
        dirty_ = true;
        emit saveNeededChanged(true);
    }
    emit undoChanged(commands_->canUndo(), commands_->canRedo());
    if (!kept) {
        emit messageRaised(QString::fromStdString(error));
        return false;
    }
    return true;
}

bool DocumentSession::redo()
{
    std::string error;
    sink_ = &context_.events;
    const bool kept = commands_->redo(&error);
    sink_ = &sliceEvents_;

    const bool changedSomething = kept && !context_.events.empty();
    announce(context_.events);
    if (changedSomething && !hasFile() && !dirty_) {
        dirty_ = true;
        emit saveNeededChanged(true);
    }
    emit undoChanged(commands_->canUndo(), commands_->canRedo());
    if (!kept) {
        emit messageRaised(QString::fromStdString(error));
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------
// files
// ---------------------------------------------------------------------------------------------

bool DocumentSession::newDocument(std::string* /*error*/)
{
    emit documentAboutToBeReplaced();
    if (repository_.isOpen()) {
        static_cast<void>(repository_.close());
    }
    path_.clear();
    sink_ = &sliceEvents_;
    pendingMedia().erase(this);
    model_.resetToNew(); // its DocumentReloaded event arrives through the sink, never persisted
    commands_->clear();
    finishDocumentLoad();
    dirty_ = false;
    emit saveNeededChanged(false);
    emit documentReplaced();
    return true;
}

bool DocumentSession::open(const std::string& path, std::string* error)
{
    emit documentAboutToBeReplaced();
    sink_ = &sliceEvents_;
    std::string log;
    const core::Status status = repository_.open(path, model_, &log);
    if (!status.ok) {
        // The document that was there is gone; fall back to an untitled new one.
        path_.clear();
        pendingMedia().erase(this);
        model_.resetToNew();
        commands_->clear();
        finishDocumentLoad();
        dirty_ = false;
        emit saveNeededChanged(false);
        emit documentReplaced();
        if (error != nullptr) {
            *error = status.message;
        }
        emit messageRaised(QString::fromStdString(status.message));
        return false;
    }
    path_ = path;
    commands_->clear();
    pendingMedia().erase(this); // another document replaced the one the media belonged to
    finishDocumentLoad();
    if (dirty_) {
        dirty_ = false;
        emit saveNeededChanged(false);
    }
    emit documentReplaced();
    return true;
}

bool DocumentSession::save(std::string* error)
{
    if (!hasFile()) {
        const std::string message = "文稿还没有文件，请使用“存储为…”";
        if (error != nullptr) {
            *error = message;
        }
        emit messageRaised(QString::fromStdString(message));
        return false;
    }
    const core::Status status = repository_.saveAll(model_);
    if (!status.ok) {
        if (error != nullptr) {
            *error = status.message;
        }
        emit messageRaised(QString::fromStdString(status.message));
        return false;
    }
    return true;
}

bool DocumentSession::saveAs(const std::string& path, std::string* error)
{
    // create() closes the previous file first, so exactly one connection stays open.
    const core::Status status = repository_.create(path, model_);
    if (!status.ok) {
        if (error != nullptr) {
            *error = status.message;
        }
        emit messageRaised(QString::fromStdString(status.message));
        return false;
    }
    path_ = path;
    // The media that waited for a file goes into the store now.
    const auto pending = pendingMedia().find(this);
    if (pending != pendingMedia().end()) {
        for (const auto& [sha, entry] : pending->second) {
            if (!repository_.media().contains(sha)) {
                std::string stored;
                static_cast<void>(repository_.media().put(entry.mimeType, entry.bytes,
                    static_cast<std::int32_t>(entry.width), static_cast<std::int32_t>(entry.height), stored));
            }
        }
        pendingMedia().erase(pending);
    }
    dirty_ = false;
    emit saveNeededChanged(false);
    return true;
}

bool DocumentSession::reload(std::string* error)
{
    if (!hasFile()) {
        const std::string message = "文稿还没有文件，请使用“存储为…”";
        if (error != nullptr) {
            *error = message;
        }
        emit messageRaised(QString::fromStdString(message));
        return false;
    }
    return open(path_, error);
}

std::string DocumentSession::displayTitle() const
{
    if (!path_.empty()) {
        const std::size_t slash = path_.find_last_of("/\\");
        return slash == std::string::npos ? path_ : path_.substr(slash + 1);
    }
    const std::string title = model_.settings().title;
    return title.empty() ? std::string("未命名") : title;
}

// ---------------------------------------------------------------------------------------------
// recalculation
// ---------------------------------------------------------------------------------------------

void DocumentSession::recalculateAll()
{
    sink_ = &sliceEvents_;
    static_cast<void>(coordinator_->recalculateAll()); // deferral is reported through the listener
    static_cast<void>(persistAndAnnounce(sliceEvents_));
}

void DocumentSession::cancelRecalculation()
{
    coordinator_->cancel(); // stops the timer through recalculationDeferred(false)
    sliceTimer_->stop();
}

void DocumentSession::setAutoRecalc(bool enabled)
{
    coordinator_->setAutoRecalc(enabled); // the document setting itself is the settings command's business
}

void DocumentSession::setRecalcBudget(std::chrono::milliseconds budget)
{
    coordinator_->setTimeBudget(budget);
}

void DocumentSession::recalculationDeferred(bool deferred)
{
    if (deferred) {
        sliceTimer_->start();
    } else {
        sliceTimer_->stop();
    }
    emit recalculationChanged(deferred);
}

void DocumentSession::sliceFinished(const formula::RecalcReport& /*report*/)
{
    static_cast<void>(persistAndAnnounce(sliceEvents_));
}

void DocumentSession::onSliceTimer()
{
    if (!coordinator_->hasPending()) {
        return;
    }
    sink_ = &sliceEvents_;
    static_cast<void>(coordinator_->continueSlice()); // sliceFinished persisted and announced
    if (coordinator_->hasPending()) {
        sliceTimer_->start();
    }
}

void DocumentSession::scriptErrors(const std::vector<std::string>& errors)
{
    for (const std::string& line : errors) {
        emit messageRaised(QString::fromStdString("脚本模块加载失败：" + line));
    }
}

// ---------------------------------------------------------------------------------------------
// SQL workbench support
// ---------------------------------------------------------------------------------------------

core::Status DocumentSession::refreshSqlSchema(bool force)
{
    // "The document's structure changed since the last rebuild" is tracked by
    // the coordinator's schema flag; the runner keeps one of its own for the
    // query tables it runs, and hears about every rebuild.
    if (!force && !coordinator_->schemaDirty()) {
        return core::Status::success();
    }
    const core::Status status = sql_->refreshSchema(model_);
    if (status.ok) {
        coordinator_->schemaRefreshed();
        runner_->schemaRefreshed();
        emit schemaChanged();
    }
    return status;
}

void DocumentSession::refreshQueryTable(core::EntityId queryTableId)
{
    if (model_.queryTableById(queryTableId) == nullptr) {
        return;
    }
    sink_ = &sliceEvents_;
    static_cast<void>(formulas_->recalc({formula::queryTableNodeKey(queryTableId)}));
    static_cast<void>(persistAndAnnounce(sliceEvents_));
}

void DocumentSession::adoptExternalChanges()
{
    commands_->clear();
    emit undoChanged(commands_->canUndo(), commands_->canRedo());
    formulas_->rebuildAll();
    coordinator_->documentReplaced();
    runner_->markSchemaDirty();
    static_cast<void>(refreshSqlSchema(true));
    sliceEvents_.clear(); // the full rewrite below supersedes whatever the changes reported
    if (repository_.isOpen()) {
        static_cast<void>(repository_.saveAll(model_));
    } else if (!dirty_) {
        dirty_ = true;
        emit saveNeededChanged(true);
    }
    emit documentReplaced();
}

void DocumentSession::setSqlTimeoutMs(int milliseconds)
{
    sql::SqlEngineSettings settings = sql_->settings();
    settings.timeoutMs = milliseconds;
    sql_->setSettings(settings);
}

// ---------------------------------------------------------------------------------------------
// media
// ---------------------------------------------------------------------------------------------

std::string DocumentSession::storeMedia(std::string_view mimeType, std::string_view bytes, int width, int height)
{
    // The store is content-addressed: the hash of the bytes names the asset,
    // whether it is written now or waits for a file.
    const std::string sha = core::Sha256::hex(bytes);
    if (repository_.isOpen()) {
        std::string stored;
        const core::Status status = repository_.media().put(mimeType, bytes, static_cast<std::int32_t>(width),
            static_cast<std::int32_t>(height), stored);
        return status.ok ? stored : std::string();
    }
    PendingMedia entry;
    entry.mimeType = std::string(mimeType);
    entry.bytes = std::string(bytes);
    entry.width = width;
    entry.height = height;
    pendingMedia()[this][sha] = std::move(entry);
    return sha;
}

std::string DocumentSession::mediaBytes(std::string_view sha256) const
{
    const std::string key(sha256);
    const auto sessionPending = pendingMedia().find(this);
    if (sessionPending != pendingMedia().end()) {
        const auto entry = sessionPending->second.find(key);
        if (entry != sessionPending->second.end()) {
            return entry->second.bytes;
        }
    }
    if (repository_.isOpen()) {
        // MediaStore::get only reads, but the repository offers no const
        // media() accessor, so the const is dropped for the lookup.
        storage::MediaStore::Asset asset;
        if (const_cast<storage::SqliteDocumentRepository&>(repository_).media().get(key, asset).ok) {
            return std::move(asset.data);
        }
    }
    return {};
}

// ---------------------------------------------------------------------------------------------
// view state: persisted, never undone
// ---------------------------------------------------------------------------------------------

void DocumentSession::setActiveSheet(core::EntityId sheetId)
{
    std::vector<core::DocumentChangeEvent> events;
    std::vector<core::DocumentChangeEvent>* const previous = sink_;
    sink_ = &events;
    model_.setMeta("active_sheet_id", std::to_string(sheetId));
    sink_ = previous;
    static_cast<void>(persistAndAnnounce(events));
}

void DocumentSession::storeSheetView(core::EntityId sheetId, double zoom, double scrollX, double scrollY)
{
    std::vector<core::DocumentChangeEvent> events;
    std::vector<core::DocumentChangeEvent>* const previous = sink_;
    sink_ = &events;
    model_.setSheetView(sheetId, zoom, scrollX, scrollY);
    sink_ = previous;
    static_cast<void>(persistAndAnnounce(events));
}

} // namespace ousia::app
