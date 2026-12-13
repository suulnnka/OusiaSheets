#include "core/types/ErrorCode.h"

#include <array>

namespace ousia::core {

namespace {

struct ErrorNames {
    std::string_view label;
    std::string_view description;
};

constexpr std::array<ErrorNames, 12> kNames{{
    {"", ""},
    {"#SYNTAX!", "语法错误"},
    {"#REF!", "引用的表格、行、列或标题已不存在"},
    {"#CYCLE!", "循环引用"},
    {"#DIV/0!", "除以零"},
    {"#TYPE!", "类型错误"},
    {"#VALUE!", "无效的参数或结果"},
    {"#NAME!", "未定义的变量或函数"},
    {"#TIMEOUT!", "计算超时"},
    {"#OOM!", "超出内存上限"},
    {"#JS_ERR!", "脚本运行时错误"},
    {"#SQL_CYCLE!", "查询表与源表之间存在循环依赖"},
}};

constexpr auto kCount = static_cast<std::size_t>(ErrorCode::SqlCycle) + 1;
static_assert(kNames.size() == kCount, "error table must list every ErrorCode");

} // namespace

std::string_view errorLabel(ErrorCode code)
{
    const auto index = static_cast<std::size_t>(code);
    if (index == 0 || index >= kNames.size()) {
        return {};
    }
    return kNames[index].label;
}

ErrorCode errorCodeFromLabel(std::string_view label)
{
    for (std::size_t i = 1; i < kNames.size(); ++i) {
        if (kNames[i].label == label) {
            return static_cast<ErrorCode>(i);
        }
    }
    return ErrorCode::None;
}

std::string_view errorDescription(ErrorCode code)
{
    const auto index = static_cast<std::size_t>(code);
    if (index == 0 || index >= kNames.size()) {
        return {};
    }
    return kNames[index].description;
}

std::string formatError(ErrorCode code, std::string_view detail)
{
    std::string out(errorLabel(code));
    if (out.empty()) {
        out = errorLabel(ErrorCode::RuntimeError);
    }
    if (!detail.empty()) {
        out += ": ";
        out.append(detail);
    }
    return out;
}

} // namespace ousia::core
