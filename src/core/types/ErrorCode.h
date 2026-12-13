#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace ousia::core {

// Spreadsheet-style error codes shared by the formula and SQL engines
// (doc 04 section 6.2 and doc 06 section 5).
enum class ErrorCode : std::int32_t {
    None = 0,
    Syntax,       // #SYNTAX!   JS syntax error or malformed cell/range reference
    Ref,          // #REF!      referenced table/row/column was deleted, or title missing
    Cycle,        // #CYCLE!    a cell depends on itself
    DivByZero,    // #DIV/0!    division by zero / infinity
    Type,         // #TYPE!     JS TypeError
    Value,        // #VALUE!    invalid argument type or NaN result
    Name,         // #NAME!     unknown variable or function (ReferenceError)
    Timeout,      // #TIMEOUT!  evaluation exceeded the sandbox time limit
    OutOfMemory,  // #OOM!      sandbox memory limit exceeded
    RuntimeError, // #JS_ERR!   user code threw
    SqlCycle,     // #SQL_CYCLE!
};

// "#SYNTAX!", "#REF!", ...
std::string_view errorLabel(ErrorCode code);
// The code errorLabel() spells exactly *label*; ErrorCode::None for anything else.
ErrorCode errorCodeFromLabel(std::string_view label);
// Short explanation used when an error cell carries no detail message.
std::string_view errorDescription(ErrorCode code);
// "<label>" or "<label>: <detail>".
std::string formatError(ErrorCode code, std::string_view detail = {});

} // namespace ousia::core
