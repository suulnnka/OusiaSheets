#include "ui/services/GroupCommand.h"

#include <utility>

namespace ousia::ui {

GroupCommand::GroupCommand(std::string label, std::vector<std::unique_ptr<app::ICommand>> steps)
    : label_(std::move(label))
    , steps_(std::move(steps))
{
    std::erase_if(steps_, [](const std::unique_ptr<app::ICommand>& step) { return step == nullptr; });
}

void GroupCommand::add(std::unique_ptr<app::ICommand> step)
{
    if (step != nullptr) {
        steps_.push_back(std::move(step));
    }
}

std::string GroupCommand::label() const
{
    return label_;
}

bool GroupCommand::execute(app::CommandContext& ctx, std::string& error)
{
    // Redo runs a second execute(): the steps that are still applied from the
    // first run are taken back first, so every step starts from the state it
    // was built against.
    for (std::size_t i = applied_; i-- > 0;) {
        steps_[i]->undo(ctx);
    }
    applied_ = 0;

    for (std::size_t i = 0; i < steps_.size(); ++i) {
        if (!steps_[i]->execute(ctx, error)) {
            // Undo what this run already did, newest first.
            for (std::size_t done = i; done-- > 0;) {
                steps_[done]->undo(ctx);
            }
            applied_ = 0;
            return false;
        }
        applied_ = i + 1;
    }
    return true;
}

void GroupCommand::undo(app::CommandContext& ctx)
{
    for (std::size_t i = applied_; i-- > 0;) {
        steps_[i]->undo(ctx);
    }
    applied_ = 0;
}

} // namespace ousia::ui
