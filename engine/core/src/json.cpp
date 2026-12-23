#include "aether/core/json.h"

#include <yyjson.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <format>
#include <memory>
#include <unordered_set>
#include <utility>

namespace aether {

std::optional<bool> Json::as_bool() const {
    if (const auto* v = std::get_if<bool>(&value_)) return *v;
    return std::nullopt;
}

std::optional<double> Json::as_number() const {
    if (const auto* v = std::get_if<std::int64_t>(&value_)) return static_cast<double>(*v);
    if (const auto* v = std::get_if<std::uint64_t>(&value_)) return static_cast<double>(*v);
    if (const auto* v = std::get_if<float>(&value_)) return static_cast<double>(*v);
    if (const auto* v = std::get_if<double>(&value_)) return *v;
    return std::nullopt;
}

std::optional<std::uint64_t> Json::as_uint() const {
    if (const auto* v = std::get_if<std::uint64_t>(&value_)) return *v;
    if (const auto* v = std::get_if<std::int64_t>(&value_); v && *v >= 0) return static_cast<std::uint64_t>(*v);
    return std::nullopt;
}

const Json* Json::find(std::string_view key) const {
    const Object* object = as_object();
    if (!object) return nullptr;
    for (const auto& [name, value] : *object) {
        if (name == key) return &value;
    }
    return nullptr;
}

Json& Json::set(std::string_view key, Json value) {
    if (!std::holds_alternative<Object>(value_)) value_ = Object{};
    auto& object = std::get<Object>(value_);
    for (auto& [name, existing] : object) {
        if (name == key) {
            existing = std::move(value);
            return *this;
        }
    }
    object.emplace_back(std::string(key), std::move(value));
    return *this;
}

Json& Json::push(Json value) {
    if (!std::holds_alternative<Array>(value_)) value_ = Array{};
    std::get<Array>(value_).push_back(std::move(value));
    return *this;
}

namespace {

// Exact: a floating value equals an integer only if it holds exactly that integer.
bool equals_integer(double real, const Json& integer) {
    if (std::trunc(real) != real) return false;  // also NaN
    if (const auto* v = integer.as_int64()) {
        return real >= -0x1p63 && real < 0x1p63 && static_cast<std::int64_t>(real) == *v;
    }
    return real >= 0 && real < 0x1p64 && static_cast<std::uint64_t>(real) == *integer.as_uint64();
}

}  // namespace

bool operator==(const Json& a, const Json& b) {
    const auto x = a.as_number();
    const auto y = b.as_number();
    if (!x || !y) return a.value_ == b.value_;
    const bool a_integer = a.as_int64() || a.as_uint64();
    const bool b_integer = b.as_int64() || b.as_uint64();
    if (a_integer && b_integer) {
        if (const auto* i = a.as_int64()) {
            return b.as_int64() ? *i == *b.as_int64() : std::cmp_equal(*i, *b.as_uint64());
        }
        return b.as_uint64() ? *a.as_uint64() == *b.as_uint64() : std::cmp_equal(*a.as_uint64(), *b.as_int64());
    }
    if (a_integer) return equals_integer(*y, a);
    if (b_integer) return equals_integer(*x, b);
    return *x == *y;
}

namespace {

struct FreeDoc {
    void operator()(yyjson_doc* doc) const { yyjson_doc_free(doc); }
    void operator()(yyjson_mut_doc* doc) const { yyjson_mut_doc_free(doc); }
};

bool has_duplicate_key(const Json::Object& object) {
    if (object.size() < 2) return false;
    if (object.size() <= 16) {
        for (std::size_t i = 1; i < object.size(); ++i) {
            for (std::size_t j = 0; j < i; ++j) {
                if (object[i].first == object[j].first) return true;
            }
        }
        return false;
    }
    std::unordered_set<std::string_view> seen;
    seen.reserve(object.size());
    return !std::ranges::all_of(object, [&](const auto& member) { return seen.insert(member.first).second; });
}

// Recursion is bounded by depth_left.
bool convert(yyjson_val* in, Json& out, std::size_t depth_left, Error& error) {
    switch (yyjson_get_type(in)) {
        case YYJSON_TYPE_NULL: out = Json(); return true;
        case YYJSON_TYPE_BOOL: out = Json(yyjson_get_bool(in)); return true;
        case YYJSON_TYPE_NUM:
            if (yyjson_is_uint(in)) out = Json(yyjson_get_uint(in));
            else if (yyjson_is_sint(in)) out = Json(yyjson_get_sint(in));
            else out = Json(yyjson_get_real(in));
            return true;
        case YYJSON_TYPE_STR: out = Json(std::string(yyjson_get_str(in), yyjson_get_len(in))); return true;
        default: break;
    }
    if (depth_left == 0) {
        error = {.code = ErrorCode::limit_exceeded, .message = "JSON is nested too deeply"};
        return false;
    }
    if (yyjson_is_arr(in)) {
        Json::Array array;
        array.reserve(yyjson_arr_size(in));
        yyjson_arr_iter it = yyjson_arr_iter_with(in);
        while (yyjson_val* item = yyjson_arr_iter_next(&it)) {
            if (!convert(item, array.emplace_back(), depth_left - 1, error)) return false;
        }
        out = Json(std::move(array));
        return true;
    }
    Json::Object object;
    object.reserve(yyjson_obj_size(in));
    yyjson_obj_iter it = yyjson_obj_iter_with(in);
    while (yyjson_val* key = yyjson_obj_iter_next(&it)) {
        auto& member = object.emplace_back(std::string(yyjson_get_str(key), yyjson_get_len(key)), Json());
        if (!convert(yyjson_obj_iter_get_val(key), member.second, depth_left - 1, error)) return false;
    }
    if (has_duplicate_key(object)) {
        error = {.code = ErrorCode::invalid_value, .message = "duplicate object key"};
        return false;
    }
    out = Json(std::move(object));
    return true;
}

yyjson_mut_val* build(yyjson_mut_doc* doc, const Json& value) {
    if (value.is_null()) return yyjson_mut_null(doc);
    if (const auto v = value.as_bool()) return yyjson_mut_bool(doc, *v);
    if (const auto* v = value.as_int64()) return yyjson_mut_sint(doc, *v);
    if (const auto* v = value.as_uint64()) return yyjson_mut_uint(doc, *v);
    if (const auto* v = value.as_float()) return yyjson_mut_float(doc, *v);
    if (const auto v = value.as_number()) return yyjson_mut_real(doc, *v);
    // Strings are referenced, not copied: `value` outlives the document.
    if (const auto* v = value.as_string()) return yyjson_mut_strn(doc, v->data(), v->size());
    if (const auto* v = value.as_array()) {
        yyjson_mut_val* array = yyjson_mut_arr(doc);
        for (const Json& item : *v) yyjson_mut_arr_append(array, build(doc, item));
        return array;
    }
    yyjson_mut_val* object = yyjson_mut_obj(doc);
    for (const auto& [key, item] : *value.as_object()) {
        yyjson_mut_obj_add(object, yyjson_mut_strn(doc, key.data(), key.size()), build(doc, item));
    }
    return object;
}

}  // namespace

Result<Json> parse_json(std::string_view text, const JsonLimits& limits) {
    if (text.size() > limits.max_bytes) {
        return fail(ErrorCode::limit_exceeded,
                    std::format("JSON is {} bytes; the limit is {}", text.size(), limits.max_bytes));
    }
    yyjson_read_err read_error{};
    // yyjson does not modify the input without YYJSON_READ_INSITU.
    const std::unique_ptr<yyjson_doc, FreeDoc> doc(yyjson_read_opts(
        const_cast<char*>(text.data()), text.size(), YYJSON_READ_NOFLAG, nullptr, &read_error));
    if (!doc) {
        if (read_error.code == YYJSON_READ_ERROR_MEMORY_ALLOCATION) std::terminate();
        return fail({.code = ErrorCode::invalid_value,
                     .message = std::format("malformed JSON at byte {}: {}", read_error.pos, read_error.msg)});
    }
    if (yyjson_doc_get_val_count(doc.get()) > limits.max_values) {
        return fail(ErrorCode::limit_exceeded,
                    std::format("JSON holds more than {} values", limits.max_values));
    }
    Json out;
    Error error;
    if (!convert(yyjson_doc_get_root(doc.get()), out, limits.max_depth, error)) return fail(std::move(error));
    return out;
}

std::string write_json(const Json& value, JsonStyle style) {
    const std::unique_ptr<yyjson_mut_doc, FreeDoc> doc(yyjson_mut_doc_new(nullptr));
    if (!doc) std::terminate();  // out of memory
    yyjson_mut_doc_set_root(doc.get(), build(doc.get(), value));
    yyjson_write_flag flags = YYJSON_WRITE_INF_AND_NAN_AS_NULL | YYJSON_WRITE_ALLOW_INVALID_UNICODE;
    if (style == JsonStyle::pretty) flags |= YYJSON_WRITE_PRETTY_TWO_SPACES;
    std::size_t length = 0;
    const std::unique_ptr<char, void (*)(void*)> text(yyjson_mut_write(doc.get(), flags, &length), std::free);
    // With these flags writing can only fail for lack of memory.
    if (!text) std::terminate();
    return std::string(text.get(), length);
}

}  // namespace aether
