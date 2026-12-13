#pragma once

#include "app/Command.h"

#include "core/util/Status.h"

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ousia::app {

// The executed commands of one document. Each one runs inside a unit of work:
//   model change -> commit hook (recalculate, persist) -> kept on the undo
// list; or, when either step refuses, taken back so that neither memory nor
// file moved (doc 02 section 4.1).
class CommandStack {
public:
    // Runs after execute() or undo() changed the model. ctx.events holds what
    // the model reported so far; what the hook adds (recalculated cells)
    // is persisted with the rest.
    using CommitHook = std::function<core::Status(CommandContext& ctx)>;

    CommandStack(CommandContext& context, CommitHook commit);
    ~CommandStack();

    CommandStack(const CommandStack&) = delete;
    CommandStack& operator=(const CommandStack&) = delete;

    // Runs *command*. False when the command or the commit hook refused it;
    // *error* then says why and nothing was kept.
    bool pushAndExecute(std::unique_ptr<ICommand> command, std::string* error = nullptr);
    bool undo(std::string* error = nullptr);
    bool redo(std::string* error = nullptr);

    bool canUndo() const { return !undo_.empty(); }
    bool canRedo() const { return !redo_.empty(); }
    std::string nextUndoLabel() const;
    std::string nextRedoLabel() const;
    std::size_t depth() const { return undo_.size(); }

    // Forgets every step (the document was replaced).
    void clear();
    // Oldest steps fall off once the list grows beyond *limit*.
    void setDepthLimit(std::size_t limit);
    // How long after a command a mergeable one is still folded into it.
    void setMergeWindow(std::chrono::milliseconds window);
    // Ends the merge chain: the selection moved or something else happened.
    void breakMerge();

private:
    bool run(std::unique_ptr<ICommand>& command, bool forward, std::string* error);

    CommandContext& context_;
    CommitHook commit_;
    std::vector<std::unique_ptr<ICommand>> undo_;
    std::vector<std::unique_ptr<ICommand>> redo_;
    std::size_t depthLimit_ = 200;
    std::chrono::milliseconds mergeWindow_{std::chrono::milliseconds{800}};
    std::chrono::steady_clock::time_point lastRun_{};
    std::uint64_t lastMergeId_ = 0;
};

} // namespace ousia::app
