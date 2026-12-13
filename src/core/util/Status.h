#pragma once

#include <string>
#include <string_view>
#include <utility>

namespace ousia::core {

// Success or failure with a human-readable message. The headless libraries
// report errors through Status instead of exceptions; `if (status)` tests for
// success.
struct Status {
    bool ok = true;
    std::string message;

    static Status success() { return Status{}; }

    static Status failure(std::string message)
    {
        return Status{false, std::move(message)};
    }

    // "<context>: <message>"
    static Status failure(std::string_view context, std::string message)
    {
        std::string text(context);
        text += ": ";
        text += message;
        return Status{false, std::move(text)};
    }

    explicit operator bool() const { return ok; }
};

} // namespace ousia::core
