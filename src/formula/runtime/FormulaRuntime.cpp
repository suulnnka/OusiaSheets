#include "formula/runtime/FormulaRuntime.h"

#include "core/model/Document.h"
#include "core/model/Grid.h"
#include "core/types/ErrorCode.h"

#include <quickjs.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iterator>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace ousia::formula {

namespace {

// The built-in spreadsheet library, embedded at build time.
constexpr char kBuiltins[] =
#include "BuiltinsJs.inc"
    ;

constexpr int kGlobalFlags = JS_EVAL_TYPE_GLOBAL;
constexpr int kCompileOnly = JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY;
constexpr int kMaxResultDepth = 32;
constexpr int kMaxProtoDepth = 64;

// Globals of the built-in library, filled by the first sandbox.
std::vector<std::string>& builtinNamesStorage()
{
    static std::vector<std::string> names;
    return names;
}

// Every global the sandbox has once the built-ins are loaded, filled by the
// first sandbox.
std::vector<std::string>& globalNamesStorage()
{
    static std::vector<std::string> names;
    return names;
}

// How many compiled column formulas are kept; a document rarely has more.
constexpr std::size_t kCompiledCacheLimit = 512;

// Cell positions of a RangeView, fixed when the range was created.
struct RangeData {
    core::EntityId gridId = core::kInvalidId;
    std::vector<int> rows;
    std::vector<int> cols;
};

// Error code of a FormulaError instance created by the host.
struct ErrorData {
    core::ErrorCode code;
};

// A finalizer only runs for objects of its own class, so the object's class
// id is the right one to hand to JS_GetOpaque.
void rangeFinalizer(JSRuntime*, JSValue value)
{
    delete static_cast<RangeData*>(JS_GetOpaque(value, JS_GetClassID(value)));
}

void errorFinalizer(JSRuntime*, JSValue value)
{
    delete static_cast<ErrorData*>(JS_GetOpaque(value, JS_GetClassID(value)));
}

const JSClassDef kRangeClass{"RangeView", &rangeFinalizer, nullptr, nullptr, nullptr};
const JSClassDef kErrorClass{"OusiaError", &errorFinalizer, nullptr, nullptr, nullptr};

bool isIdentifier(std::string_view name)
{
    const auto leading = [](char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$'; };
    if (name.empty() || !leading(name.front())) {
        return false;
    }
    return std::all_of(name.begin(), name.end(), [&](char c) { return leading(c) || (c >= '0' && c <= '9'); });
}

// The line of the user's formula an error stack points at; 0 when the stack
// does not say. *offset* is the number of wrapper lines above the formula.
int formulaLine(std::string_view stack, int offset)
{
    constexpr std::string_view kMarker = "<formula>:";
    const std::size_t hit = stack.rfind(kMarker);
    if (hit == std::string_view::npos) {
        return 0;
    }
    int line = 0;
    for (std::size_t i = hit + kMarker.size(); i < stack.size() && stack[i] >= '0' && stack[i] <= '9'; ++i) {
        line = line * 10 + (stack[i] - '0');
    }
    return std::max(0, line - offset);
}

JSValue cellFunction(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int);
JSValue rangeFunction(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int);
JSValue rangeValuesFunction(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv);
JSValue cellRowFunction(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv);
JSValue cellColFunction(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv);

const JSCFunctionListEntry kHostFunctions[]{
    JS_CFUNC_MAGIC_DEF("__C", 1, cellFunction, 0),
    JS_CFUNC_MAGIC_DEF("__R", 1, rangeFunction, 0),
    JS_CFUNC_DEF("__rangeValues", 1, rangeValuesFunction),
    JS_CFUNC_DEF("__cellRow", 0, cellRowFunction),
    JS_CFUNC_DEF("__cellCol", 0, cellColFunction),
};

// The globals the sandbox had before the built-ins were loaded differ from
// the ones it has afterwards by exactly the built-in library. Only its
// functions are remembered: completion offers functions, not classes.
void rememberBuiltinNames(JSContext* ctx, const std::vector<std::string>& before, JSValueConst global,
    const std::vector<std::string>& after)
{
    std::vector<std::string>& names = builtinNamesStorage();
    if (!names.empty() || after.empty()) {
        return;
    }
    const std::unordered_set<std::string> standard(before.begin(), before.end());
    for (const auto& name : after) {
        if (standard.count(name) != 0) {
            continue;
        }
        JSValue value = JS_GetPropertyStr(ctx, global, name.c_str());
        // A class is a function too, but its source text starts with "class".
        bool callable = JS_IsFunction(ctx, value) != 0;
        if (callable) {
            std::size_t length = 0;
            const char* source = JS_ToCStringLen(ctx, &length, value);
            callable = source == nullptr || !std::string_view(source, length).starts_with("class");
            if (source != nullptr) {
                JS_FreeCString(ctx, source);
            }
        }
        JS_FreeValue(ctx, value);
        if (callable) {
            names.push_back(name);
        }
    }
}

} // namespace

struct FormulaRuntime::Impl {
    JSRuntime* rt = nullptr;
    JSContext* ctx = nullptr;
    JSClassID rangeClass = 0;
    JSClassID errorClass = 0;
    JSValue rangeProto = JS_UNDEFINED;
    JSValue errorProto = JS_UNDEFINED;
    JSValue cellFn = JS_UNDEFINED;
    JSValue rangeFn = JS_UNDEFINED;
    // The wrapper functions of column formulas, by program text. They belong
    // to the cache, not to the operation that compiled them.
    std::unordered_map<std::string, JSValue> compiled;
    std::deque<std::string> compiledOrder;
    // Evaluated custom modules; they stay alive as long as their exports.
    std::vector<JSValue> loadedModules;
    std::vector<std::string> userGlobals;
    std::unordered_map<std::string, const core::CustomFunction*> modules;

    // The script in progress.
    const ValueSource* source = nullptr;
    const FormulaIr* ir = nullptr;
    Location where;
    const std::function<bool()>* cancelChecker = nullptr;
    std::chrono::steady_clock::time_point deadline{};
    bool deadlineActive = false;
    bool interrupted = false;

    // JS values the host created during the current operation. They are
    // released together when it ends, which keeps every early return safe.
    std::vector<JSValue> owned;

    ~Impl()
    {
        if (ctx == nullptr) {
            JS_FreeRuntime(rt);
            return;
        }
        releaseOwned();
        for (const auto& [program, function] : compiled) {
            JS_FreeValue(ctx, function);
        }
        for (JSValue module : loadedModules) {
            JS_FreeValue(ctx, module);
        }
        JS_FreeValue(ctx, rangeProto);
        JS_FreeValue(ctx, errorProto);
        JS_FreeValue(ctx, cellFn);
        JS_FreeValue(ctx, rangeFn);
        JS_FreeContext(ctx);
        JS_FreeRuntime(rt);
    }

    JSValue own(JSValue value)
    {
        owned.push_back(value);
        return value;
    }

    void releaseOwned()
    {
        for (JSValue value : owned) {
            JS_FreeValue(ctx, value);
        }
        owned.clear();
    }

    void clearException()
    {
        JS_FreeValue(ctx, JS_GetException(ctx));
    }

    std::string text(JSValueConst string)
    {
        std::size_t length = 0;
        const char* raw = JS_ToCStringLen(ctx, &length, string);
        std::string out(raw != nullptr ? raw : "", raw != nullptr ? length : 0);
        if (raw != nullptr) {
            JS_FreeCString(ctx, raw);
        }
        return out;
    }

    std::string atomText(JSAtom atom)
    {
        const char* raw = JS_AtomToCString(ctx, atom);
        std::string out(raw != nullptr ? raw : "");
        if (raw != nullptr) {
            JS_FreeCString(ctx, raw);
        }
        return out;
    }

    // A string property of an object; "" when it is not a string.
    std::string property(JSValueConst object, const char* name)
    {
        JSValue value = own(JS_GetPropertyStr(ctx, object, name));
        return JS_IsString(value) ? text(value) : std::string{};
    }

    JSValue makeError(core::ErrorCode code, std::string_view message)
    {
        JSValue object = JS_NewObjectProtoClass(ctx, errorProto, errorClass);
        if (JS_IsException(object)) {
            return object;
        }
        JS_SetOpaque(object, new ErrorData{code});
        const std::string_view label = core::errorLabel(code);
        JS_DefinePropertyValueStr(ctx, object, "code", JS_NewStringLen(ctx, label.data(), label.size()), JS_PROP_C_W_E);
        JS_DefinePropertyValueStr(ctx, object, "message", JS_NewStringLen(ctx, message.data(), message.size()), JS_PROP_C_W_E);
        JS_DefinePropertyValueStr(ctx, object, "name", JS_NewString(ctx, "FormulaError"), JS_PROP_C_W_E);
        return object;
    }

    JSValue throwCellError(core::ErrorCode code, std::string_view message)
    {
        return JS_Throw(ctx, makeError(code, message));
    }

    // A host error, or an error the script made with "new FormulaError(...)":
    // those carry their code in the "code" property instead of in the opaque
    // pointer.
    bool isErrorObject(JSValueConst value)
    {
        return JS_IsObject(value) && (JS_GetOpaque(value, errorClass) != nullptr || hasErrorPrototype(value));
    }

    bool hasErrorPrototype(JSValueConst value)
    {
        if (!JS_IsObject(errorProto)) {
            return false;
        }
        const void* target = JS_VALUE_GET_PTR(errorProto);
        JSValue current = JS_GetPrototype(ctx, value);
        bool found = false;
        for (int depth = 0; JS_IsObject(current) && depth < kMaxProtoDepth; ++depth) {
            if (JS_VALUE_GET_PTR(current) == target) {
                found = true;
                break;
            }
            JSValue next = JS_GetPrototype(ctx, current);
            if (JS_IsException(next)) {
                clearException();
                break;
            }
            JS_FreeValue(ctx, current);
            current = next;
        }
        JS_FreeValue(ctx, current);
        return found;
    }

    // The grid and rectangle of the reference named by the first argument of
    // a host call. Throws a FormulaError and returns null when the reference
    // no longer resolves (a deleted table, column or cell). The bounds are
    // empty — not an error — for a row offset past the first or last data row.
    const core::Grid* resolveSlot(int argc, JSValueConst* argv, std::optional<ReferenceBounds>& bounds)
    {
        std::int32_t slot = 0;
        if (argc < 1) {
            throwCellError(core::ErrorCode::Value, "缺少引用编号");
            return nullptr;
        }
        if (JS_ToInt32(ctx, &slot, argv[0]) < 0) {
            return nullptr;
        }
        if (ir == nullptr || slot < 0 || slot >= static_cast<int>(ir->refs.size())) {
            throwCellError(core::ErrorCode::Value, "无效的引用编号");
            return nullptr;
        }
        const RefSlot& ref = ir->refs[static_cast<std::size_t>(slot)];
        const core::Grid* grid = source->grid(ref.tableId);
        if (grid == nullptr) {
            throwCellError(core::ErrorCode::Ref, "引用的表格已不存在");
            return nullptr;
        }
        bounds = FormulaCompiler::resolveReference(*grid, ref, where.rowPos);
        if (!bounds.has_value()) {
            throwCellError(core::ErrorCode::Ref, "引用的行、列或标题已不存在");
            return nullptr;
        }
        return grid;
    }

    // The wrapper function of a column formula, compiled on first use.
    // JS_EXCEPTION when the formula does not compile; never caches a failure.
    JSValue wrapper(const std::string& program)
    {
        if (const auto it = compiled.find(program); it != compiled.end()) {
            return it->second;
        }
        JSValue function = JS_Eval(ctx, program.c_str(), program.size(), "<formula>", kGlobalFlags);
        if (JS_IsException(function)) {
            return function;
        }
        if (compiled.size() >= kCompiledCacheLimit) {
            const std::string oldest = compiledOrder.front();
            compiledOrder.pop_front();
            JS_FreeValue(ctx, compiled[oldest]);
            compiled.erase(oldest);
        }
        compiledOrder.push_back(program);
        compiled.emplace(program, function);
        return function;
    }

    JSValue cellToJs(const core::Grid& grid, int rowPos, int colPos)
    {
        const core::CellValue& value = grid.valueAt(rowPos, colPos);
        switch (value.type()) {
        case core::CellValueType::Empty:
        case core::CellValueType::Computed: return JS_NULL;
        case core::CellValueType::Number:
        case core::CellValueType::Duration: return JS_NewFloat64(ctx, value.number());
        case core::CellValueType::Boolean: return JS_NewBool(ctx, value.boolean());
        case core::CellValueType::DateTime: return JS_NewDate(ctx, value.number());
        case core::CellValueType::String: return JS_NewStringLen(ctx, value.text().data(), value.text().size());
        case core::CellValueType::Error: return makeError(value.errorCode(), value.errorMessage());
        case core::CellValueType::Json: {
            JSValue parsed = JS_ParseJSON(ctx, value.text().data(), value.text().size(), "<cell>");
            if (JS_IsException(parsed)) {
                clearException();
                return JS_NewStringLen(ctx, value.text().data(), value.text().size());
            }
            return parsed;
        }
        }
        return JS_NULL;
    }

    core::CellValue describeException(JSValueConst exception, int lineOffset)
    {
        using core::ErrorCode;
        if (interrupted) {
            return core::CellValue::error(ErrorCode::Timeout, "计算超时，已中断");
        }
        std::string name;
        std::string message;
        ErrorCode code = ErrorCode::RuntimeError;
        if (JS_IsObject(exception)) {
            if (isErrorObject(exception)) {
                const auto* data = static_cast<const ErrorData*>(JS_GetOpaque(exception, errorClass));
                ErrorCode code = data != nullptr ? data->code : core::errorCodeFromLabel(property(exception, "code"));
                if (code == ErrorCode::None) {
                    code = ErrorCode::RuntimeError;
                }
                return core::CellValue::error(code, property(exception, "message"));
            }
            name = property(exception, "name");
            message = property(exception, "message");
            if (name == "SyntaxError") {
                code = ErrorCode::Syntax;
                if (const int line = formulaLine(property(exception, "stack"), lineOffset); line > 0) {
                    message += "（第 " + std::to_string(line) + " 行）";
                }
            } else if (name == "ReferenceError") {
                code = ErrorCode::Name;
            } else if (name == "TypeError") {
                code = ErrorCode::Type;
            } else if (name == "RangeError") {
                code = ErrorCode::Value;
            } else if (name == "InternalError") {
                if (message.find("memory") != std::string::npos) {
                    code = ErrorCode::OutOfMemory;
                } else if (message.find("interrupted") != std::string::npos) {
                    code = ErrorCode::Timeout;
                }
            }
        } else if (JS_IsString(exception)) {
            message = text(exception);
        }
        return core::CellValue::error(code, message);
    }

    core::CellValue takeException(int lineOffset)
    {
        JSValue exception = JS_GetException(ctx);
        core::CellValue described = describeException(exception, lineOffset);
        JS_FreeValue(ctx, exception);
        return described;
    }

    // Depth-first search for a FormulaError inside a result structure: such
    // a value must propagate instead of being stored as JSON.
    bool findErrorValue(JSValueConst value, int depth, JSValue* found)
    {
        if (!JS_IsObject(value) || JS_IsDate(value) || JS_IsFunction(ctx, value)) {
            return false;
        }
        if (isErrorObject(value)) {
            *found = JS_DupValue(ctx, value);
            return true;
        }
        if (depth <= 0) {
            return false;
        }
        std::vector<JSValue> items;
        if (JS_IsArray(value)) {
            std::int64_t length = 0;
            if (JS_GetLength(ctx, value, &length) < 0) {
                clearException();
                return false;
            }
            for (std::int64_t i = 0; i < length; ++i) {
                items.push_back(JS_GetPropertyUint32(ctx, value, static_cast<std::uint32_t>(i)));
            }
        } else {
            JSPropertyEnum* entries = nullptr;
            std::uint32_t count = 0;
            if (JS_GetOwnPropertyNames(ctx, &entries, &count, value, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
                clearException();
                return false;
            }
            for (std::uint32_t i = 0; i < count; ++i) {
                items.push_back(JS_GetProperty(ctx, value, entries[i].atom));
                JS_FreeAtom(ctx, entries[i].atom);
            }
            js_free(ctx, entries);
        }
        bool foundError = false;
        for (const JSValue item : items) {
            foundError = findErrorValue(item, depth - 1, found);
            if (foundError) {
                break;
            }
        }
        for (const JSValue item : items) {
            JS_FreeValue(ctx, item);
        }
        return foundError;
    }

    core::CellValue toCellValue(JSValueConst value, int lineOffset)
    {
        using core::CellValue;
        using core::ErrorCode;
        if (JS_IsUndefined(value) || JS_IsNull(value)) {
            return {};
        }
        if (JS_IsBool(value)) {
            return CellValue::boolean(JS_ToBool(ctx, value) > 0);
        }
        if (JS_IsNumber(value)) {
            double number = 0.0;
            JS_ToFloat64(ctx, &number, value);
            if (std::isnan(number)) {
                return CellValue::error(ErrorCode::Value, "结果为 NaN");
            }
            if (std::isinf(number)) {
                return CellValue::error(ErrorCode::DivByZero, "结果为无穷大（可能除以了 0）");
            }
            return CellValue::number(number);
        }
        if (JS_IsString(value)) {
            return CellValue::text(text(value));
        }
        if (JS_IsDate(value)) {
            double milliseconds = 0.0;
            JS_ToFloat64(ctx, &milliseconds, value);
            return CellValue::dateTimeMs(milliseconds);
        }
        if (!JS_IsObject(value)) {
            return CellValue::error(ErrorCode::Value, "公式返回了无法存储的值（Symbol 或 BigInt）");
        }
        if (JS_IsFunction(ctx, value)) {
            return CellValue::error(ErrorCode::Value, "公式不能返回函数");
        }
        JSValue found = JS_UNDEFINED;
        if (findErrorValue(value, kMaxResultDepth, &found)) {
            core::CellValue error = describeException(found, lineOffset);
            JS_FreeValue(ctx, found);
            return error;
        }
        JSValue serialized = JS_JSONStringify(ctx, value, JS_UNDEFINED, JS_UNDEFINED);
        if (JS_IsException(serialized) || JS_IsUndefined(serialized)) {
            if (JS_IsException(serialized)) {
                clearException();
            }
            JS_FreeValue(ctx, serialized);
            return CellValue::error(ErrorCode::Value, "结果无法序列化为 JSON（可能包含循环引用）");
        }
        std::string json = text(serialized);
        JS_FreeValue(ctx, serialized);
        return CellValue::json(std::move(json));
    }

    std::vector<std::string> globalNames(JSValueConst object)
    {
        std::vector<std::string> names;
        JSPropertyEnum* entries = nullptr;
        std::uint32_t count = 0;
        // Every own string property, enumerable or not: the JavaScript
        // globals (Date, Math, ...) are not enumerable, and a column titled
        // like one of them has to be bracketed in a formula (doc 04 section 2.4).
        if (JS_GetOwnPropertyNames(ctx, &entries, &count, object, JS_GPN_STRING_MASK) < 0) {
            clearException();
            return names;
        }
        for (std::uint32_t i = 0; i < count; ++i) {
            names.push_back(atomText(entries[i].atom));
            JS_FreeAtom(ctx, entries[i].atom);
        }
        js_free(ctx, entries);
        return names;
    }

    void beginScript(int timeoutMs)
    {
        deadline = timeoutMs > 0 ? std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs)
                                 : std::chrono::steady_clock::time_point::max();
        deadlineActive = true;
        interrupted = false;
    }

    void endScript()
    {
        deadlineActive = false;
        ir = nullptr;
    }

    static int onInterrupt(JSContext*, void* opaque)
    {
        auto& impl = *static_cast<Impl*>(opaque);
        if (!impl.deadlineActive) {
            return 0;
        }
        const bool expired = std::chrono::steady_clock::now() >= impl.deadline;
        const bool cancelled = !expired && impl.cancelChecker != nullptr && *impl.cancelChecker && (*impl.cancelChecker)();
        if (!expired && !cancelled) {
            return 0;
        }
        impl.interrupted = true;
        return 1;
    }

    // "./helpers.js" and "helpers" both name the module "helpers".
    static char* normalizeModule(JSContext* ctx, const char*, const char* name, void*)
    {
        std::string normalized(name);
        while (normalized.starts_with("./")) {
            normalized.erase(0, 2);
        }
        if (normalized.ends_with(".js") && normalized.size() > 3) {
            normalized.erase(normalized.size() - 3);
        }
        char* copy = static_cast<char*>(js_malloc(ctx, normalized.size() + 1));
        if (copy != nullptr) {
            std::memcpy(copy, normalized.c_str(), normalized.size() + 1);
        }
        return copy;
    }

    static JSModuleDef* loadModule(JSContext* ctx, const char* name, void* opaque)
    {
        auto& impl = *static_cast<Impl*>(opaque);
        const auto it = impl.modules.find(name);
        if (it == impl.modules.end()) {
            JS_ThrowReferenceError(ctx, "找不到模块 '%s'", name);
            return nullptr;
        }
        const std::string& code = it->second->code;
        JSValue compiled = JS_Eval(ctx, code.c_str(), code.size(), name, kCompileOnly);
        if (JS_IsException(compiled)) {
            return nullptr;
        }
        // The runtime lists the compiled module from now on, so the
        // reference held by the value is dropped here, as in quickjs-libc.
        auto* module = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(compiled));
        JS_FreeValue(ctx, compiled);
        return module;
    }

    void createRuntime(const RuntimeSettings& settings)
    {
        rt = JS_NewRuntime();
        ctx = rt != nullptr ? JS_NewContext(rt) : nullptr;
        if (ctx == nullptr) {
            return;
        }
        JS_SetContextOpaque(ctx, this);
        JS_SetMemoryLimit(rt, settings.memoryLimitBytes);
        JS_SetMaxStackSize(rt, settings.stackSizeBytes);
        JS_SetInterruptHandler(rt, &Impl::onInterrupt, this);
        JS_NewClassID(rt, &rangeClass);
        JS_NewClassID(rt, &errorClass);
        JS_NewClass(rt, rangeClass, &kRangeClass);
        JS_NewClass(rt, errorClass, &kErrorClass);
        JS_SetModuleLoaderFunc(rt, &Impl::normalizeModule, &Impl::loadModule, this);

        JSValue global = own(JS_GetGlobalObject(ctx));
        const std::vector<std::string> before = globalNames(global);
        JSValue loaded = JS_Eval(ctx, kBuiltins, sizeof(kBuiltins) - 1, "<builtins>", kGlobalFlags);
        if (JS_IsException(loaded)) {
            clearException();
        }
        JS_FreeValue(ctx, loaded);
        std::vector<std::string> names = globalNames(global);
        rememberBuiltinNames(ctx, before, global, names);
        if (globalNamesStorage().empty() && !names.empty()) {
            globalNamesStorage() = std::move(names);
        }

        JSValue rangeClassValue = own(JS_GetPropertyStr(ctx, global, "RangeView"));
        JSValue errorClassValue = own(JS_GetPropertyStr(ctx, global, "FormulaError"));
        if (JS_IsFunction(ctx, rangeClassValue)) {
            rangeProto = JS_GetPropertyStr(ctx, rangeClassValue, "prototype");
        }
        if (JS_IsFunction(ctx, errorClassValue)) {
            errorProto = JS_GetPropertyStr(ctx, errorClassValue, "prototype");
        }

        // __C and __R are only handed to a formula's wrapper function; the
        // three helpers the built-ins call are ordinary globals.
        JSValue host = own(JS_NewObject(ctx));
        JS_SetPropertyFunctionList(ctx, host, kHostFunctions, static_cast<int>(std::size(kHostFunctions)));
        cellFn = JS_GetPropertyStr(ctx, host, "__C");
        rangeFn = JS_GetPropertyStr(ctx, host, "__R");
        for (const char* name : {"__rangeValues", "__cellRow", "__cellCol"}) {
            JS_SetPropertyStr(ctx, global, name, JS_GetPropertyStr(ctx, host, name));
        }
        releaseOwned();
    }
};

namespace {

FormulaRuntime::Impl& self(JSContext* ctx)
{
    return *static_cast<FormulaRuntime::Impl*>(JS_GetContextOpaque(ctx));
}

// __C(slot): the value of one cell — by its name, or the row so many rows up
// or down of the formula's own column. Reading an error cell throws; a row
// offset past the first or last data row reads as null, so that "余额$1 ?? 0"
// handles the edge of the table.
JSValue cellFunction(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int)
{
    FormulaRuntime::Impl& impl = self(ctx);
    std::optional<ReferenceBounds> bounds;
    const core::Grid* grid = impl.resolveSlot(argc, argv, bounds);
    if (grid == nullptr) {
        return JS_EXCEPTION;
    }
    if (bounds->isEmpty()) {
        return JS_NULL;
    }
    if (!bounds->isSingleCell()) {
        return impl.throwCellError(core::ErrorCode::Value, "此处需要单个单元格，而不是区域");
    }
    JSValue value = impl.cellToJs(*grid, bounds->row1, bounds->col1);
    if (!JS_IsException(value) && impl.isErrorObject(value)) {
        return JS_Throw(ctx, value);
    }
    return value;
}

// __R(slot): a RangeView over the referenced rectangle.
JSValue rangeFunction(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv, int)
{
    FormulaRuntime::Impl& impl = self(ctx);
    std::optional<ReferenceBounds> bounds;
    const core::Grid* grid = impl.resolveSlot(argc, argv, bounds);
    if (grid == nullptr) {
        return JS_EXCEPTION;
    }
    auto data = std::make_unique<RangeData>();
    data->gridId = grid->id();
    for (int r = bounds->row1; r <= bounds->row2; ++r) {
        data->rows.push_back(r);
    }
    for (int c = bounds->col1; c <= bounds->col2; ++c) {
        data->cols.push_back(c);
    }
    const std::int64_t rowCount = static_cast<std::int64_t>(data->rows.size());
    const std::int64_t colCount = static_cast<std::int64_t>(data->cols.size());

    JSValue view = JS_NewObjectProtoClass(ctx, impl.rangeProto, impl.rangeClass);
    if (JS_IsException(view)) {
        return JS_EXCEPTION;
    }
    JS_SetOpaque(view, data.release());
    if (JS_DefinePropertyValueStr(ctx, view, "rowCount", JS_NewInt64(ctx, rowCount), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, view, "colCount", JS_NewInt64(ctx, colCount), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, view);
        return JS_EXCEPTION;
    }
    return view;
}

// __rangeValues(view): the cells of a range, row-major, as a plain array.
// Error cells appear as FormulaError values.
JSValue rangeValuesFunction(JSContext* ctx, JSValueConst, int argc, JSValueConst* argv)
{
    FormulaRuntime::Impl& impl = self(ctx);
    RangeData* data = argc >= 1 ? static_cast<RangeData*>(JS_GetOpaque(argv[0], impl.rangeClass)) : nullptr;
    if (data == nullptr) {
        return JS_ThrowTypeError(ctx, "需要一个区域引用");
    }
    const core::Grid* grid = impl.source->grid(data->gridId);
    if (grid == nullptr) {
        return impl.throwCellError(core::ErrorCode::Ref, "引用的表格已不存在");
    }
    JSValue array = JS_NewArray(ctx);
    if (JS_IsException(array)) {
        return array;
    }
    std::uint32_t index = 0;
    for (const int r : data->rows) {
        if (r < 0 || r >= grid->rowCount()) {
            continue; // the table shrank after the range was created
        }
        for (const int c : data->cols) {
            if (c < 0 || c >= grid->colCount()) {
                continue;
            }
            JSValue item = impl.cellToJs(*grid, r, c);
            if (JS_IsException(item)) {
                JS_FreeValue(ctx, array);
                return JS_EXCEPTION;
            }
            JS_SetPropertyUint32(ctx, array, index++, item);
        }
    }
    return array;
}

JSValue cellRowFunction(JSContext* ctx, JSValueConst, int, JSValueConst*)
{
    return JS_NewInt32(ctx, self(ctx).where.rowPos + 1);
}

JSValue cellColFunction(JSContext* ctx, JSValueConst, int, JSValueConst*)
{
    return JS_NewInt32(ctx, self(ctx).where.colPos + 1);
}

} // namespace

namespace {

// Exports a module's functions as globals and, when the module name is a
// valid identifier, as a "module.function" namespace.
void publishModule(FormulaRuntime::Impl& impl, JSValueConst global, const std::string& moduleName, JSValueConst space,
    FormulaRuntime::ScriptLoadResult& result)
{
    JSContext* ctx = impl.ctx;
    JSPropertyEnum* exports = nullptr;
    std::uint32_t count = 0;
    if (JS_GetOwnPropertyNames(ctx, &exports, &count, space, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
        result.errors.push_back(moduleName + ": 无法读取导出: " + impl.takeException(0).errorMessage());
        return;
    }
    std::vector<std::pair<std::string, JSAtom>> functions;
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::string exportName = impl.atomText(exports[i].atom);
        JSValue value = impl.own(JS_GetProperty(ctx, space, exports[i].atom));
        if (!JS_IsFunction(ctx, value)) {
            continue;
        }
        const JSAtom atom = JS_NewAtom(ctx, exportName.c_str());
        // An existing name belongs to the built-ins or to an earlier module;
        // it is never replaced silently.
        if (JS_HasProperty(ctx, global, atom) != 0) {
            result.errors.push_back(moduleName + ": 导出的函数 " + exportName + " 与已有名称冲突，已跳过");
            JS_FreeAtom(ctx, atom);
        } else if (JS_SetProperty(ctx, global, atom, JS_DupValue(ctx, value)) < 0) {
            impl.clearException();
            JS_FreeAtom(ctx, atom);
        } else {
            impl.userGlobals.push_back(exportName);
            result.functionNames.push_back(exportName);
            functions.emplace_back(exportName, atom);
        }
    }
    js_free(ctx, exports);

    if (isIdentifier(moduleName) && !functions.empty()) {
        const JSAtom moduleAtom = JS_NewAtom(ctx, moduleName.c_str());
        if (JS_HasProperty(ctx, global, moduleAtom) != 0) {
            result.errors.push_back("模块名 " + moduleName + " 与已有名称冲突，无法写成 " + moduleName + ".函数");
        } else {
            JSValue namespaceObject = JS_NewObject(ctx);
            for (const auto& [exportName, atom] : functions) {
                JS_SetProperty(ctx, namespaceObject, atom, JS_GetProperty(ctx, space, atom));
            }
            JS_SetProperty(ctx, global, moduleAtom, namespaceObject);
            impl.userGlobals.push_back(moduleName);
            result.moduleNames.push_back(moduleName);
        }
        JS_FreeAtom(ctx, moduleAtom);
    }
    for (const auto& [exportName, atom] : functions) {
        JS_FreeAtom(ctx, atom);
    }
}

} // namespace

FormulaRuntime::FormulaRuntime(const ValueSource& source, RuntimeSettings settings)
    : impl_(std::make_unique<Impl>())
    , settings_(std::move(settings))
{
    impl_->source = &source;
    impl_->cancelChecker = &settings_.cancelChecker;
    impl_->createRuntime(settings_);
}

FormulaRuntime::~FormulaRuntime() = default;

void FormulaRuntime::applyLimits(std::size_t memoryLimitBytes, std::size_t stackSizeBytes)
{
    JS_SetMemoryLimit(impl_->rt, memoryLimitBytes);
    JS_SetMaxStackSize(impl_->rt, stackSizeBytes);
}

const std::vector<std::string>& FormulaRuntime::builtinNames()
{
    return builtinNamesStorage();
}

const std::vector<std::string>& FormulaRuntime::globalNames()
{
    return globalNamesStorage();
}

EvalOutcome FormulaRuntime::evaluate(const FormulaIr& ir, const Location& where)
{
    EvalOutcome outcome;
    Impl& impl = *impl_;
    if (impl.ctx == nullptr) {
        outcome.value = core::CellValue::error(core::ErrorCode::OutOfMemory, "无法创建脚本沙箱");
        return outcome;
    }
    const auto start = std::chrono::steady_clock::now();
    JS_UpdateStackTop(impl.rt);
    impl.releaseOwned();

    // Wrapper line 1 holds "use strict"; in expression mode line 2 holds the
    // "return (" in front of the formula.
    const int lineOffset = ir.blockMode ? 1 : 2;
    const std::string body = FormulaCompiler::executable(ir);
    const std::string program = ir.blockMode
        ? "(function(__C, __R) {\"use strict\";\n" + body + "\n})"
        : "(function(__C, __R) {\"use strict\";\nreturn (\n" + body + "\n);\n})";

    impl.beginScript(settings_.timeoutMs);
    impl.ir = &ir;
    impl.where = where;
    JSValue function = impl.wrapper(program);
    if (JS_IsException(function)) {
        outcome.value = impl.takeException(lineOffset);
    } else {
        JSValueConst arguments[2] = {impl.cellFn, impl.rangeFn};
        JSValue result = JS_Call(impl.ctx, function, JS_UNDEFINED, 2, arguments);
        if (JS_IsException(result)) {
            outcome.value = impl.takeException(lineOffset);
        } else {
            outcome.value = impl.toCellValue(result, lineOffset);
            JS_FreeValue(impl.ctx, result);
        }
    }
    outcome.interrupted = impl.interrupted;
    outcome.elapsedMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    impl.endScript();
    impl.releaseOwned();
    return outcome;
}

core::CellValue FormulaRuntime::syntaxErrorOf(const FormulaIr& ir)
{
    Impl& impl = *impl_;
    if (impl.ctx == nullptr) {
        return core::CellValue::error(core::ErrorCode::RuntimeError, "无法创建脚本沙箱");
    }
    JS_UpdateStackTop(impl.rt);

    // The wrapper of evaluate(), line for line, so that an error names the
    // same line of the formula.
    const int lineOffset = ir.blockMode ? 1 : 2;
    const std::string body = FormulaCompiler::executable(ir);
    const std::string program = ir.blockMode
        ? "(function(__C, __R) {\"use strict\";\n" + body + "\n})"
        : "(function(__C, __R) {\"use strict\";\nreturn (\n" + body + "\n);\n})";
    JSValue function = JS_Eval(impl.ctx, program.c_str(), program.size(), "<formula>", kGlobalFlags);
    if (JS_IsException(function)) {
        return impl.takeException(lineOffset);
    }
    JS_FreeValue(impl.ctx, function);
    return {};
}

FormulaRuntime::ScriptLoadResult FormulaRuntime::loadCustomFunctions(const std::vector<core::CustomFunction>& modules)
{
    ScriptLoadResult result;
    Impl& impl = *impl_;
    if (impl.ctx == nullptr) {
        result.errors.push_back("无法创建脚本沙箱");
        return result;
    }
    JS_UpdateStackTop(impl.rt);
    impl.releaseOwned();

    // The previous generation goes first: its globals, then its modules.
    JSValue global = impl.own(JS_GetGlobalObject(impl.ctx));
    for (const auto& name : impl.userGlobals) {
        const JSAtom atom = JS_NewAtom(impl.ctx, name.c_str());
        JS_DeleteProperty(impl.ctx, global, atom, 0);
        JS_FreeAtom(impl.ctx, atom);
    }
    impl.userGlobals.clear();
    for (JSValue module : impl.loadedModules) {
        JS_FreeValue(impl.ctx, module);
    }
    impl.loadedModules.clear();
    impl.modules.clear();
    for (const auto& module : modules) {
        if (module.enabled) {
            impl.modules[module.name] = &module;
        }
    }

    impl.beginScript(settings_.timeoutMs);
    for (const auto& [name, module] : impl.modules) {
        // Compiled first: only the compiled value carries the module
        // definition. It stays referenced for as long as the exports are used.
        JSValue compiled = JS_Eval(impl.ctx, module->code.c_str(), module->code.size(), name.c_str(), kCompileOnly);
        if (JS_IsException(compiled)) {
            result.errors.push_back(name + ": " + impl.takeException(0).errorMessage());
            continue;
        }
        impl.loadedModules.push_back(compiled);
        auto* definition = static_cast<JSModuleDef*>(JS_VALUE_GET_PTR(compiled));

        // Linking and running report through a promise, not through an
        // exception: a module is only published when that promise did not
        // reject.
        JSValue outcome = JS_EvalFunction(impl.ctx, JS_DupValue(impl.ctx, compiled));
        std::string failure;
        if (JS_IsException(outcome)) {
            failure = impl.takeException(0).errorMessage();
        } else {
            if (JS_PromiseState(impl.ctx, outcome) == JS_PROMISE_REJECTED) {
                JSValue reason = JS_PromiseResult(impl.ctx, outcome);
                failure = impl.describeException(reason, 0).errorMessage();
                JS_FreeValue(impl.ctx, reason);
            }
            JS_FreeValue(impl.ctx, outcome);
        }
        if (!failure.empty()) {
            result.errors.push_back(name + ": " + failure);
            continue;
        }
        publishModule(impl, global, name, impl.own(JS_GetModuleNamespace(impl.ctx, definition)), result);
    }
    impl.endScript();
    impl.releaseOwned();
    return result;
}

std::optional<core::CellValue> FormulaRuntime::evaluateExpression(const std::string& expression, std::string* error)
{
    // No document stands behind a free expression, so references cannot be
    // resolved; everything else works as in a cell.
    FormulaCompiler::Environment environment;
    const CompileResult compiled = FormulaCompiler::compile(expression, environment);
    if (!compiled.ok) {
        if (error != nullptr) {
            *error = compiled.error;
        }
        return std::nullopt;
    }
    const EvalOutcome outcome = evaluate(compiled.ir, Location{});
    if (outcome.value.isError()) {
        if (error != nullptr) {
            *error = core::formatError(outcome.value.errorCode(), outcome.value.errorMessage());
        }
        return std::nullopt;
    }
    return outcome.value;
}

} // namespace ousia::formula
