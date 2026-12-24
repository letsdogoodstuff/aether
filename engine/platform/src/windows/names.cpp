#include "../names.h"

#include <array>
#include <string>

#include "win.h"

namespace aether::platform {

namespace fs = std::filesystem;

bool is_link(fs::file_status status) {
    return status.type() == fs::file_type::symlink || status.type() == fs::file_type::junction;
}

bool same_name(const fs::path& a, const fs::path& b) {
    const std::wstring& x = a.native();
    const std::wstring& y = b.native();
    if (x == L"\\" || x == L"/") return y == L"\\" || y == L"/";
    return ::CompareStringOrdinal(x.data(), static_cast<int>(x.size()), y.data(), static_cast<int>(y.size()), TRUE) == CSTR_EQUAL;
}

bool means_another_name(const fs::path& name) {
    const std::wstring& text = name.native();
    if (text.ends_with(L'.') || text.ends_with(L' ')) return true;  // the system cuts these off
    for (const wchar_t c : text) {
        if (c < 32 || std::wstring_view(L"<>:\"|?*").contains(c)) return true;  // a colon names a stream of a file
    }
    // Devices, also with an extension and with spaces before it.
    std::wstring stem = text.substr(0, text.find(L'.'));
    while (stem.ends_with(L' ')) stem.pop_back();
    constexpr std::array<std::wstring_view, 6> devices{L"con", L"prn", L"aux", L"nul", L"conin$", L"conout$"};
    const auto is = [&](std::wstring_view device) {
        return ::CompareStringOrdinal(stem.data(), static_cast<int>(stem.size()), device.data(), static_cast<int>(device.size()), TRUE) == CSTR_EQUAL;
    };
    for (const std::wstring_view device : devices) {
        if (is(device)) return true;
    }
    if (stem.size() != 4 || !std::wstring_view(L"0123456789\u00b9\u00b2\u00b3").contains(stem[3])) return false;
    stem.pop_back();
    return is(L"com") || is(L"lpt");
}

std::string_view refused_root(const fs::path& path) {
    if (path.has_root_name() && !path.has_root_directory()) return "a path with a drive needs a \\ after it";
    if (!path.has_root_name() && path.has_root_directory()) return "an absolute path needs a drive";
    return {};
}

fs::path long_path(const fs::path& path) {
    if (path.native().size() < MAX_PATH - 12 || path.native().starts_with(L"\\\\")) return path;
    std::error_code error;
    fs::path whole = fs::absolute(path, error);
    if (error) return path;
    return L"\\\\?\\" + whole.make_preferred().native();
}

}  // namespace aether::platform
