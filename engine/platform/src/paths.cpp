#include <algorithm>
#include <deque>
#include <format>
#include <string_view>
#include <system_error>

#include "aether/platform/files.h"
#include "names.h"

namespace aether::platform {
namespace {

namespace fs = std::filesystem;

bool has_nul(const fs::path& path) { return path.native().find(fs::path::value_type{}) != fs::path::string_type::npos; }

}  // namespace

bool is_link(const fs::path& path) {
    std::error_code ignored;
    return is_link(fs::symlink_status(path, ignored));
}

Result<fs::path> resolve_within(const fs::path& root, const fs::path& path) {
    if (has_nul(path) || has_nul(root)) return fail(ErrorCode::invalid_value, "path contains a NUL byte");
    std::error_code ec;
    const fs::path base = fs::canonical(root, ec);
    if (ec) return fail(ErrorCode::not_found, "root does not exist: " + ec.message(), root.string());

    if (const std::string_view why = refused_root(path); !why.empty()) return fail(ErrorCode::permission_denied, std::string(why), path.string());
    fs::path current = path.is_absolute() ? path.root_path() : base;
    const fs::path relative = path.relative_path();
    std::deque<fs::path> pending(relative.begin(), relative.end());
    int links = 0;
    while (!pending.empty()) {
        const fs::path part = std::move(pending.front());
        pending.pop_front();
        if (part.empty() || part == ".") continue;
        if (part == "..") {
            current = current.parent_path();
            continue;
        }
        if (means_another_name(part)) return fail(ErrorCode::invalid_value, "this name means another file here", path.string());
        const fs::path next = current / part;
        const fs::file_status status = fs::symlink_status(next, ec);
        if (ec && status.type() != fs::file_type::not_found) {
            return fail(ErrorCode::permission_denied, "cannot inspect path: " + ec.message(), next.string());
        }
        if (!is_link(status)) {
            current = next;
            continue;
        }
        if (++links > 40) return fail(ErrorCode::invalid_value, "too many symbolic links", path.string());
        const fs::path target = fs::read_symlink(next, ec);
        if (ec) return fail(ErrorCode::permission_denied, "cannot read link: " + ec.message(), next.string());
        if (const std::string_view why = refused_root(target); !why.empty()) return fail(ErrorCode::permission_denied, std::string(why), next.string());
        if (target.is_absolute()) current = target.root_path();
        const fs::path rest = target.relative_path();
        pending.insert(pending.begin(), rest.begin(), rest.end());
    }
    const auto [end, rest] = std::mismatch(base.begin(), base.end(), current.begin(), current.end(), same_name);
    if (end != base.end()) {
        return fail(ErrorCode::permission_denied, "path is outside the allowed directory", path.string());
    }
    fs::path inside = base;  // spelled as the root is, also where capitals do not count
    for (auto part = rest; part != current.end(); ++part) inside /= *part;
    return inside;
}

}  // namespace aether::platform
