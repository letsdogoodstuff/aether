#include "aether/core/error.h"

#include <format>

namespace aether {

std::string_view to_string(ErrorCode code) {
    switch (code) {
        case ErrorCode::unknown_command: return "unknown_command";
        case ErrorCode::invalid_value: return "invalid_value";
        case ErrorCode::not_found: return "not_found";
        case ErrorCode::ambiguous: return "ambiguous";
        case ErrorCode::conflict: return "conflict";
        case ErrorCode::permission_denied: return "permission_denied";
        case ErrorCode::limit_exceeded: return "limit_exceeded";
        case ErrorCode::capability_missing: return "capability_missing";
        case ErrorCode::compile_failed: return "compile_failed";
        case ErrorCode::cancelled: return "cancelled";
        case ErrorCode::timeout: return "timeout";
        case ErrorCode::device_lost: return "device_lost";
        case ErrorCode::internal: return "internal";
    }
    return "internal";
}

namespace {
// Truncates on a UTF-8 boundary.
std::string clip(std::string_view text, std::size_t max) {
    if (text.size() <= max) return std::string(text);
    std::size_t end = max;
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80) --end;
    return std::string(text.substr(0, end)) + "...";
}

void bound(Error& error) {
    for (std::string* text : {&error.message, &error.path, &error.hint}) {
        if (text->size() > kMaxErrorText) *text = clip(*text, kMaxErrorText - 3);
    }
    if (error.got) error.got = summarize(*error.got);
}
}  // namespace

std::unexpected<Errors> fail(Error error) {
    bound(error);
    Errors errors;
    errors.push_back(std::move(error));
    return std::unexpected(std::move(errors));
}

std::unexpected<Errors> fail(ErrorCode code, std::string message, std::string path) {
    return fail(Error{.code = code, .message = std::move(message), .path = std::move(path)});
}

std::unexpected<Errors> fail(Errors errors) {
    for (Error& error : errors) bound(error);
    return std::unexpected(std::move(errors));
}

Json to_json(const Error& unbounded) {
    Error error = unbounded;
    bound(error);
    Json out = Json::make_object();
    out.set("code", to_string(error.code));
    out.set("message", error.message);
    if (!error.path.empty()) out.set("path", error.path);
    if (error.detail) out.set("got", *error.detail);
    else if (error.got) out.set("got", *error.got);
    if (!error.hint.empty()) out.set("hint", error.hint);
    out.set("retryable", error.retryable);
    return out;
}

Json to_json(const Errors& errors) {
    if (errors.empty()) return to_json(Error{.message = "failure without an error"});
    Json out = to_json(errors.front());
    if (errors.size() > 1) {
        Json all = Json::make_array();
        for (const Error& error : errors) all.push(to_json(error));
        out.set("errors", std::move(all));
    }
    return out;
}

void add_error(Errors& errors, Error error) {
    bound(error);
    if (errors.size() + 1 < kMaxErrors) {
        errors.push_back(std::move(error));
    } else if (errors.size() + 1 == kMaxErrors) {
        errors.push_back({.code = ErrorCode::limit_exceeded, .message = "further errors omitted"});
    }
}

std::string join_path(std::string_view prefix, std::string_view key) {
    if (prefix.empty()) return clip(key, 64);
    return std::string(prefix) + "." + clip(key, 64);
}

std::string index_path(std::string_view prefix, std::size_t index) {
    return std::format("{}[{}]", prefix, index);
}

Json summarize(const Json& value) {
    if (const auto* text = value.as_string()) return Json(clip(*text, 200));
    if (const auto* array = value.as_array()) {
        if (array->size() > 16) return Json(std::format("<array of {}>", array->size()));
        Json out = Json::make_array();
        for (const Json& item : *array) {
            out.push(item.as_array() || item.as_object() ? Json("<nested>") : summarize(item));
        }
        return out;
    }
    if (const auto* object = value.as_object()) {
        if (object->size() > 16) return Json(std::format("<object of {}>", object->size()));
        Json out = Json::make_object();
        for (const auto& [key, item] : *object) {
            out.set(clip(key, 64), item.as_array() || item.as_object() ? Json("<nested>") : summarize(item));
        }
        return out;
    }
    return value;
}

}  // namespace aether
