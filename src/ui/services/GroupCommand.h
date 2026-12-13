#pragma once

#include "app/Command.h"

#include <memory>
#include <string>
#include <vector>

namespace ousia::ui {

// Several commands as one undo step: a paste that edits values, installs
// formulas and sets styles is one action for the user (PRD section 4.3).
// The steps run in order; the first refusal takes the executed ones back at
// once, so the group either applies completely or not at all.
class GroupCommand : public app::ICommand {
public:
    GroupCommand(std::string label, std::vector<std::unique_ptr<app::ICommand>> steps = {});

    // Appends one step; empty steps are dropped.
    void add(std::unique_ptr<app::ICommand> step);

    std::size_t size() const { return steps_.size(); }

    // ICommand
    std::string label() const override;
    bool execute(app::CommandContext& ctx, std::string& error) override;
    void undo(app::CommandContext& ctx) override;

private:
    std::string label_;
    std::vector<std::unique_ptr<app::ICommand>> steps_;
    // How many steps are applied right now: all of them after a successful
    // execute(), fewer when a step refused (those were taken back at once).
    std::size_t applied_ = 0;
};

} // namespace ousia::ui
