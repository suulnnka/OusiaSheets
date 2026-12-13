#include "app/CommandStack.h"

#include <utility>

namespace ousia::app {

namespace {

using Clock = std::chrono::steady_clock;

} // namespace

CommandStack::CommandStack(CommandContext& context, CommitHook commit)
    : context_(context)
    , commit_(std::move(commit))
{
}

CommandStack::~CommandStack() = default;

// One attempt to move the document a step forward (execute / redo) or back
// (undo), followed by the commit hook. When either side refuses, the other
// direction of the command brings the model back and nothing was kept: the
// events are dropped, so neither the file nor the UI heard about the attempt.
bool CommandStack::run(std::unique_ptr<ICommand>& command, bool forward, std::string* error)
{
    context_.events.clear();
    std::string failure;
    if (forward) {
        if (!command->execute(context_, failure)) {
            context_.events.clear();
            if (error != nullptr) {
                *error = std::move(failure);
            }
            return false;
        }
    } else {
        command->undo(context_);
    }
    const core::Status status = commit_(context_);
    if (!status.ok) {
        if (error != nullptr) {
            *error = status.message;
        }
        context_.events.clear();
        if (forward) {
            command->undo(context_); // rollback: nothing of this was persisted or announced
        } else {
            std::string ignored;
            static_cast<void>(command->execute(context_, ignored)); // restore the undone state
        }
        context_.events.clear();
        return false;
    }
    return true;
}

bool CommandStack::pushAndExecute(std::unique_ptr<ICommand> command, std::string* error)
{
    if (command == nullptr) {
        if (error != nullptr) {
            *error = "没有可执行的命令";
        }
        return false;
    }
    if (!run(command, true, error)) {
        return false;
    }

    // An action that changed nothing must not become an undo step.
    if (context_.events.empty()) {
        return true;
    }

    const std::uint64_t id = command->mergeId();
    const bool withinWindow = lastRun_ != Clock::time_point{} && Clock::now() - lastRun_ <= mergeWindow_;
    const bool merged = id != 0 && lastMergeId_ == id && !undo_.empty() && undo_.back()->mergeId() == id
        && withinWindow && undo_.back()->tryMerge(*command);
    if (!merged) {
        undo_.push_back(std::move(command));
        redo_.clear();
        if (undo_.size() > depthLimit_) {
            undo_.erase(undo_.begin(), undo_.begin() + static_cast<std::ptrdiff_t>(undo_.size() - depthLimit_));
        }
    }
    lastRun_ = Clock::now();
    lastMergeId_ = id;
    return true;
}

bool CommandStack::undo(std::string* error)
{
    if (undo_.empty()) {
        return false;
    }
    std::unique_ptr<ICommand> command = std::move(undo_.back());
    undo_.pop_back();
    if (!run(command, false, error)) {
        undo_.push_back(std::move(command)); // the state was restored; the step stays undoable
        return false;
    }
    redo_.push_back(std::move(command));
    return true;
}

bool CommandStack::redo(std::string* error)
{
    if (redo_.empty()) {
        return false;
    }
    std::unique_ptr<ICommand> command = std::move(redo_.back());
    redo_.pop_back();
    if (!run(command, true, error)) {
        redo_.push_back(std::move(command));
        return false;
    }
    undo_.push_back(std::move(command));
    return true;
}

std::string CommandStack::nextUndoLabel() const
{
    return undo_.empty() ? std::string() : undo_.back()->label();
}

std::string CommandStack::nextRedoLabel() const
{
    return redo_.empty() ? std::string() : redo_.back()->label();
}

void CommandStack::clear()
{
    undo_.clear();
    redo_.clear();
    lastMergeId_ = 0;
    lastRun_ = Clock::time_point{};
}

void CommandStack::setDepthLimit(std::size_t limit)
{
    depthLimit_ = limit;
    if (undo_.size() > depthLimit_) {
        undo_.erase(undo_.begin(), undo_.begin() + static_cast<std::ptrdiff_t>(undo_.size() - depthLimit_));
    }
}

void CommandStack::setMergeWindow(std::chrono::milliseconds window)
{
    mergeWindow_ = window;
}

void CommandStack::breakMerge()
{
    lastMergeId_ = 0;
}

} // namespace ousia::app
