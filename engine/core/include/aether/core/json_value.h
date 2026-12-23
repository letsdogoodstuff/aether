#pragma once

#include <concepts>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace aether {

// A JSON value that owns everything it contains; copies are deep. Objects keep insertion order.
// Floats are kept as floats so they are written with float precision (0.1f prints as 0.1).
class Json {
public:
    using Array = std::vector<Json>;
    using Member = std::pair<std::string, Json>;
    using Object = std::vector<Member>;

    Json() = default;
    Json(std::nullptr_t) {}
    Json(bool value) : value_(value) {}
    template <std::signed_integral T>
    Json(T value) : value_(static_cast<std::int64_t>(value)) {}
    template <std::unsigned_integral T>
        requires(!std::same_as<T, bool>)
    Json(T value) : value_(static_cast<std::uint64_t>(value)) {}
    Json(float value) : value_(value) {}
    Json(double value) : value_(value) {}
    Json(const char* value) : value_(std::string(value)) {}
    Json(std::string_view value) : value_(std::string(value)) {}
    Json(std::string value) : value_(std::move(value)) {}
    Json(Array value) : value_(std::move(value)) {}
    Json(Object value) : value_(std::move(value)) {}

    static Json make_array() { return Json(Array{}); }
    static Json make_object() { return Json(Object{}); }

    bool is_null() const { return std::holds_alternative<std::monostate>(value_); }
    std::optional<bool> as_bool() const;
    std::optional<double> as_number() const;          // any numeric kind
    std::optional<std::uint64_t> as_uint() const;     // non-negative integers only
    const float* as_float() const { return std::get_if<float>(&value_); }
    const std::int64_t* as_int64() const { return std::get_if<std::int64_t>(&value_); }
    const std::uint64_t* as_uint64() const { return std::get_if<std::uint64_t>(&value_); }
    const std::string* as_string() const { return std::get_if<std::string>(&value_); }
    const Array* as_array() const { return std::get_if<Array>(&value_); }
    const Object* as_object() const { return std::get_if<Object>(&value_); }

    // Object lookup, linear. Null if this is not an object or the key is absent.
    const Json* find(std::string_view key) const;
    // Object insert or replace; turns a non-object into an empty object first.
    Json& set(std::string_view key, Json value);
    // Array append; turns a non-array into an empty array first.
    Json& push(Json value);

    // Numbers compare by exact value whatever their kind; NaN equals nothing.
    friend bool operator==(const Json& a, const Json& b);

private:
    std::variant<std::monostate, bool, std::int64_t, std::uint64_t, float, double, std::string, Array, Object>
        value_;
};

}  // namespace aether
