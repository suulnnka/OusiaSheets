#include "core/types/CellValue.h"

#include "core/util/Text.h"

namespace ousia::core {

namespace {

double bitsOf(ErrorCode code)
{
    return static_cast<double>(static_cast<std::int32_t>(code));
}

} // namespace

CellValue CellValue::number(double value)
{
    CellValue out;
    out.type_ = CellValueType::Number;
    out.number_ = value;
    return out;
}

CellValue CellValue::text(std::string value)
{
    CellValue out;
    out.type_ = CellValueType::String;
    out.text_ = std::move(value);
    return out;
}

CellValue CellValue::boolean(bool value)
{
    CellValue out;
    out.type_ = CellValueType::Boolean;
    out.number_ = value ? 1.0 : 0.0;
    return out;
}

CellValue CellValue::dateTime(std::int64_t unixMs)
{
    return dateTimeMs(static_cast<double>(unixMs));
}

CellValue CellValue::dateTimeMs(double unixMs)
{
    CellValue out;
    out.type_ = CellValueType::DateTime;
    out.number_ = unixMs;
    return out;
}

CellValue CellValue::durationMs(double ms)
{
    CellValue out;
    out.type_ = CellValueType::Duration;
    out.number_ = ms;
    return out;
}

CellValue CellValue::json(std::string jsonText)
{
    CellValue out;
    out.type_ = CellValueType::Json;
    out.text_ = std::move(jsonText);
    return out;
}

CellValue CellValue::error(ErrorCode code, std::string message)
{
    CellValue out;
    out.type_ = CellValueType::Error;
    out.number_ = bitsOf(code);
    out.text_ = std::move(message);
    return out;
}

CellValue CellValue::formula()
{
    CellValue out;
    out.type_ = CellValueType::Formula;
    return out;
}

bool CellValue::isNumeric() const
{
    switch (type_) {
    case CellValueType::Number:
    case CellValueType::Boolean:
    case CellValueType::DateTime:
    case CellValueType::Duration: return true;
    default: return false;
    }
}

std::optional<double> CellValue::numeric() const
{
    if (isNumeric()) {
        return number_;
    }
    return std::nullopt;
}

ErrorCode CellValue::errorCode() const
{
    if (type_ != CellValueType::Error) {
        return ErrorCode::None;
    }
    const auto code = static_cast<std::int32_t>(number_);
    if (code <= 0 || code > static_cast<std::int32_t>(ErrorCode::SqlCycle)) {
        return ErrorCode::RuntimeError;
    }
    return static_cast<ErrorCode>(code);
}

const std::string& CellValue::errorMessage() const
{
    return text_;
}

std::string CellValue::toPlainString() const
{
    switch (type_) {
    case CellValueType::Empty: return {};
    case CellValueType::String:
    case CellValueType::Json: return text_;
    case CellValueType::Boolean: return number_ != 0.0 ? "true" : "false";
    case CellValueType::Error: return std::string(errorLabel(errorCode()));
    case CellValueType::Number:
    case CellValueType::DateTime:
    case CellValueType::Duration: return shortestNumber(number_);
    case CellValueType::Formula: return {};
    }
    return {};
}

bool operator==(const CellValue& a, const CellValue& b)
{
    return a.type_ == b.type_ && a.number_ == b.number_ && a.text_ == b.text_;
}

} // namespace ousia::core
