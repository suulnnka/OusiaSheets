#pragma once

#include "formula/transpiler/FormulaCompiler.h"
#include "formula/transpiler/FormulaIr.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <unordered_map>
#include <optional>
#include <string>
#include <vector>

namespace ousia::core {
struct CustomFunction;
}

namespace ousia::formula {

// Where the runtime reads cell values from: the live document on the engine's
// own thread, or a snapshot on a compute worker.
class ValueSource {
public:
    virtual ~ValueSource() = default;
    virtual const core::Grid* grid(core::EntityId id) const = 0;
};

class DocumentValueSource : public ValueSource {
public:
    explicit DocumentValueSource(const core::DocumentModel& document) : document_(document) {}

    const core::Grid* grid(core::EntityId id) const override { return document_.gridById(id); }

private:
    const core::DocumentModel& document_;
};

struct RuntimeSettings {
    int timeoutMs = 2000;
    std::size_t memoryLimitBytes = std::size_t{32} << 20;
    std::size_t stackSizeBytes = std::size_t{512} << 10;
    // Polled together with the timeout; returning true aborts the script.
    std::function<bool()> cancelChecker;
};

// Outcome of one evaluation.
struct EvalOutcome {
    core::CellValue value;
    double elapsedMs = 0.0;
    // The sandbox stopped the script because of the timeout or a cancellation.
    bool interrupted = false;
};

// QuickJS-ng sandbox (doc 04 section 6). One runtime and context per engine —
// and therefore per thread — with the built-in library and the user's function
// modules loaded, hard memory / stack / time limits, and no access to files,
// network, processes or environment.
class FormulaRuntime {
public:
    explicit FormulaRuntime(const ValueSource& source, RuntimeSettings settings = {});
    ~FormulaRuntime();

    FormulaRuntime(const FormulaRuntime&) = delete;
    FormulaRuntime& operator=(const FormulaRuntime&) = delete;

    struct ScriptLoadResult {
        // One entry per module that failed to load or export.
        std::vector<std::string> errors;
        // Exported functions, usable as global names.
        std::vector<std::string> functionNames;
        // Modules usable as "module.function".
        std::vector<std::string> moduleNames;
    };

    // (Re)loads the user's function modules, replacing the previously loaded
    // ones. A broken module is reported and skipped; the others stay usable.
    ScriptLoadResult loadCustomFunctions(const std::vector<core::CustomFunction>& modules);

    // Evaluates the compiled formula of a column for the data row at *where*.
    // A column's formula is compiled once and its function kept, however many
    // rows it is computed for.
    EvalOutcome evaluate(const FormulaIr& ir, const Location& where);

    // The #SYNTAX! a formula's JavaScript would raise, before anything is
    // stored: empty when it parses. Compiles the same wrapper evaluate() runs,
    // without running it.
    core::CellValue syntaxErrorOf(const FormulaIr& ir);

    // Evaluates a free expression with the built-in and custom functions
    // available (the script library's quick test). Cell references are not
    // available because there is no document behind the expression.
    std::optional<core::CellValue> evaluateExpression(const std::string& expression, std::string* error);

    // Globals of the built-in library, for completion and conflict checks.
    static const std::vector<std::string>& builtinNames();
    // Every name the sandbox defines before the user's modules are loaded:
    // the JavaScript globals and the built-ins. A column title that collides
    // with one has to be bracketed in a formula.
    static const std::vector<std::string>& globalNames();

    RuntimeSettings& settings() { return settings_; }
    // Memory and stack limits while the runtime lives; timeoutMs is read live.
    void applyLimits(std::size_t memoryLimitBytes, std::size_t stackSizeBytes);
    const RuntimeSettings& settings() const { return settings_; }

    // Public only because QuickJS host callbacks reach the sandbox through it.
    struct Impl;

private:
    std::unique_ptr<Impl> impl_;
    RuntimeSettings settings_;
};

} // namespace ousia::formula
