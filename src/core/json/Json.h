#pragma once

#include <concepts>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ousia::core {

// Minimal JSON document used for every *_json column of the .ousia schema and
// for formula_ir_json. Objects keep their keys sorted so that serialisation is
// deterministic (content hashes, stable diffs), and integers round-trip as
// integers.
class Json {
public:
    using Array = std::vector<Json>;
    using Object = std::map<std::string, Json, std::less<>>;
    enum class Type { Null, Boolean, Integer, Real, String, Array, Object };

    Json() = default;
    Json(std::nullptr_t) {}
    Json(bool value) : type_(Type::Boolean), boolean_(value) {}

    template <typename T>
        requires(std::is_integral_v<T> && !std::is_same_v<T, bool>)
    Json(T value) : type_(Type::Integer), integer_(static_cast<std::int64_t>(value))
    {
        if constexpr (std::is_unsigned_v<T>) {
            if constexpr (sizeof(T) >= sizeof(std::int64_t)) {
                if (value > static_cast<std::uint64_t>(INT64_MAX)) {
                    type_ = Type::Real;
                    real_ = static_cast<double>(value);
                }
            }
        }
    }

    Json(double value) : type_(Type::Real), real_(value) {}
    Json(std::string value) : type_(Type::String), string_(std::move(value)) {}
    Json(std::string_view value) : type_(Type::String), string_(value) {}
    Json(const char* value) : type_(Type::String), string_(value) {}
    Json(Array value) : type_(Type::Array), array_(std::move(value)) {}
    Json(Object value) : type_(Type::Object), object_(std::move(value)) {}

    static Json array() { return Json(Array{}); }
    static Json object() { return Json(Object{}); }
    static Json fromStrings(const std::vector<std::string>& values);
    static std::vector<std::string> toStrings(const Json& array);

    Type type() const { return type_; }
    bool isNull() const { return type_ == Type::Null; }
    bool isBoolean() const { return type_ == Type::Boolean; }
    bool isInteger() const { return type_ == Type::Integer; }
    bool isReal() const { return type_ == Type::Real; }
    bool isNumber() const { return isInteger() || isReal(); }
    bool isString() const { return type_ == Type::String; }
    bool isArray() const { return type_ == Type::Array; }
    bool isObject() const { return type_ == Type::Object; }

    // --- typed accessors (lenient: a mismatch yields the fallback) -----------------
    bool toBool(bool fallback = false) const;
    std::int64_t toInt(std::int64_t fallback = 0) const;
    double toDouble(double fallback = 0.0) const;
    // Strings are returned verbatim; scalars are serialised; containers yield the fallback.
    std::string toString(std::string fallback = {}) const;

    // --- object access -------------------------------------------------------------
    // Const access to a missing key (or a non-object) yields a shared null value.
    const Json& operator[](std::string_view key) const;
    // Mutable access turns a null value into an object and inserts the key.
    Json& operator[](std::string_view key);
    const Json* find(std::string_view key) const;
    bool contains(std::string_view key) const;
    void set(std::string_view key, Json value) { (*this)[key] = std::move(value); }
    void erase(std::string_view key);
    const Object& items() const;

    // --- array access --------------------------------------------------------------
    Json& push_back(Json value);
    std::size_t size() const;
    bool empty() const { return size() == 0; }
    const Json& operator[](std::size_t index) const;
    Json& operator[](std::size_t index);
    const Array& elements() const;

    // --- serialisation -------------------------------------------------------------
    // Returns nullopt and fills *error on malformed input.
    static std::optional<Json> parse(std::string_view text, std::string* error = nullptr);
    std::string dump() const;
    void dumpTo(std::string& out) const;

    friend bool operator==(const Json& a, const Json& b);
    friend bool operator!=(const Json& a, const Json& b) { return !(a == b); }

private:
    static const Json& nullValue();
    void makeArray();
    void makeObject();

    Type type_ = Type::Null;
    bool boolean_ = false;
    std::int64_t integer_ = 0;
    double real_ = 0.0;
    std::string string_;
    Array array_;
    Object object_;
};

} // namespace ousia::core
