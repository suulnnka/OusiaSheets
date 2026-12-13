#pragma once

#include "core/types/ErrorCode.h"

#include <cstdint>
#include <optional>
#include <string>

namespace ousia::core {

// Numeric values match the .ousia schema (cells.value_type / cached_type).
enum class CellValueType : std::int8_t {
    Empty = 0,
    Number = 1,
    String = 2,
    Boolean = 3,
    DateTime = 4, // milliseconds since the Unix epoch (UTC)
    Duration = 5, // milliseconds
    // Storage marker (cells.value_type = 6): the row holds the cached result
    // of a formula column's data row. No in-memory value ever carries it —
    // such a cell simply holds its result.
    Computed = 6,
    Error = 7,
    Json = 8, // raw JSON text of an object/array
};

// A tagged cell value. Numbers, booleans, dates, durations and error codes
// share the double payload; text carries strings, JSON documents and error
// messages. Copyable, two machine words plus a string.
class CellValue {
public:
    CellValue() = default;

    static CellValue number(double value);
    static CellValue text(std::string value);
    static CellValue boolean(bool value);
    static CellValue dateTime(std::int64_t unixMs);
    static CellValue dateTimeMs(double unixMs);
    static CellValue durationMs(double ms);
    static CellValue json(std::string jsonText);
    static CellValue error(ErrorCode code, std::string message = {});

    CellValueType type() const { return type_; }
    bool isEmpty() const { return type_ == CellValueType::Empty; }
    bool isError() const { return type_ == CellValueType::Error; }

    // True for Number, Boolean, DateTime and Duration.
    bool isNumeric() const;
    // Numeric view of the value; nullopt for anything else (strings are not
    // coerced here — coercion is a policy of the consumer).
    std::optional<double> numeric() const;

    // Raw payload accessors, meaningful only for the matching types.
    double number() const { return number_; }
    bool boolean() const { return number_ != 0.0; }
    const std::string& text() const { return text_; }
    ErrorCode errorCode() const;
    const std::string& errorMessage() const;

    // Unformatted text: numbers in shortest round-trip notation, booleans as
    // true/false, errors as their label. Empty yields "".
    std::string toPlainString() const;

    // Exact comparison: same type, same number bits, same text.
    friend bool operator==(const CellValue& a, const CellValue& b);
    friend bool operator!=(const CellValue& a, const CellValue& b) { return !(a == b); }

private:
    CellValueType type_ = CellValueType::Empty;
    double number_ = 0.0;
    std::string text_;
};

} // namespace ousia::core
