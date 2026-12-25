#include "aether/platform/files.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <format>
#include <string>
#include <system_error>
#include <vector>

#include "win.h"

namespace aether::platform {
namespace {

namespace fs = std::filesystem;

std::unexpected<Errors> io_error(std::string_view what, const fs::path& path, DWORD code) {
    const ErrorCode kind = code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND            ? ErrorCode::not_found
                           : code == ERROR_ACCESS_DENIED || code == ERROR_SHARING_VIOLATION        ? ErrorCode::permission_denied
                           : code == ERROR_INVALID_NAME || code == ERROR_FILENAME_EXCED_RANGE      ? ErrorCode::invalid_value
                                                                                                    : ErrorCode::internal;
    return fail(kind, std::format("{}: {}", what, std::system_category().message(static_cast<int>(code))), path.string());
}

bool has_nul(const fs::path& path) { return path.native().find(L'\0') != fs::path::string_type::npos; }

// What scans or indexes a new file holds it for an instant.
template <class Try>
bool patiently(Try&& attempt) {
    for (int tries = 0;; ++tries) {
        if (attempt()) return true;
        const DWORD code = ::GetLastError();
        if ((code != ERROR_SHARING_VIOLATION && code != ERROR_ACCESS_DENIED && code != ERROR_LOCK_VIOLATION) || tries == 40) {
            ::SetLastError(code);
            return false;
        }
        ::Sleep(5);
    }
}

constexpr DWORD kShareAll = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

template <class String>
Result<String> read_whole(const fs::path& path, std::size_t max_bytes, Links links) {
    if (has_nul(path)) return fail(ErrorCode::invalid_value, "path contains a NUL byte");
    // Shared with everybody, so that reading never keeps a writer from replacing the file.
    const Handle file(::CreateFileW(long_path(path).c_str(), GENERIC_READ, kShareAll, nullptr, OPEN_EXISTING,
                                    FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_BACKUP_SEMANTICS |
                                        (links == Links::refuse ? FILE_FLAG_OPEN_REPARSE_POINT : 0), nullptr));
    if (!file) return io_error("cannot open", path, ::GetLastError());
    if (FILE_ATTRIBUTE_TAG_INFO tag{}; links == Links::refuse &&
                                       ::GetFileInformationByHandleEx(file.get(), FileAttributeTagInfo, &tag, sizeof tag) &&
                                       (tag.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 && IsReparseTagNameSurrogate(tag.ReparseTag)) {
        return fail(ErrorCode::permission_denied, "it is a link", path.string());
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (::GetFileType(file.get()) != FILE_TYPE_DISK || !::GetFileInformationByHandle(file.get(), &info) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return fail(ErrorCode::invalid_value, "not a regular file", path.string());
    }
    String out;
    const std::uint64_t size = (std::uint64_t{info.nFileSizeHigh} << 32) | info.nFileSizeLow;
    // Sized once: a buffer that grows leaves each smaller one behind.
    if (size > 0) out.reserve(static_cast<std::size_t>(std::min<std::uint64_t>(size, max_bytes)));
    std::array<char, 1 << 16> buffer;
    for (;;) {
        DWORD n = 0;
        if (!::ReadFile(file.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &n, nullptr)) {
            return io_error("cannot read", path, ::GetLastError());
        }
        if (n == 0) return out;
        if (n > max_bytes - out.size()) {
            return fail(ErrorCode::limit_exceeded, std::format("file is larger than {} bytes", max_bytes), path.string());
        }
        out.append(buffer.data(), n);
    }
}

// Renames an open file over another, which readers may go on reading (since Windows 10 1607, on NTFS).
bool rename_over(HANDLE file, const std::wstring& target) {
    // FILE_RENAME_IGNORE_READONLY_ATTRIBUTE, which only the headers for drivers name: a read-only file is replaced too.
    constexpr DWORD kIgnoreReadonly = 0x40;
    std::vector<std::byte> bytes(sizeof(FILE_RENAME_INFO) + target.size() * sizeof(wchar_t));
    auto* const info = ::new (bytes.data()) FILE_RENAME_INFO{};
    info->Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS | kIgnoreReadonly;
    info->FileNameLength = static_cast<DWORD>(target.size() * sizeof(wchar_t));
    std::copy(target.begin(), target.end(), info->FileName);
    return ::SetFileInformationByHandle(file, FileRenameInfoEx, info, static_cast<DWORD>(bytes.size()));
}

}  // namespace

Result<void> create_private_file(const fs::path& path, std::string_view data) {
    if (has_nul(path)) return fail(ErrorCode::invalid_value, "path contains a NUL byte");
    // An access list of one entry, for whoever runs this, and nothing inherited from the folder.
    HANDLE process = nullptr;
    if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &process)) return io_error("cannot tell the user", path, ::GetLastError());
    alignas(TOKEN_USER) unsigned char token[sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE];
    DWORD size = 0;
    const BOOL told = ::GetTokenInformation(process, TokenUser, token, sizeof(token), &size);
    const DWORD why = ::GetLastError();
    ::CloseHandle(process);
    if (!told) return io_error("cannot tell the user", path, why);
    const PSID user = reinterpret_cast<const TOKEN_USER*>(token)->User.Sid;
    alignas(ACL) unsigned char list[sizeof(ACL) + sizeof(ACCESS_ALLOWED_ACE) + SECURITY_MAX_SID_SIZE];
    SECURITY_DESCRIPTOR descriptor;
    ACL* const acl = reinterpret_cast<ACL*>(list);
    if (!::InitializeAcl(acl, sizeof(list), ACL_REVISION) || !::AddAccessAllowedAce(acl, ACL_REVISION, FILE_ALL_ACCESS, user) ||
        !::InitializeSecurityDescriptor(&descriptor, SECURITY_DESCRIPTOR_REVISION) || !::SetSecurityDescriptorDacl(&descriptor, TRUE, acl, FALSE) ||
        !::SetSecurityDescriptorControl(&descriptor, SE_DACL_PROTECTED, SE_DACL_PROTECTED))
        return io_error("cannot make an access list", path, ::GetLastError());
    SECURITY_ATTRIBUTES attributes{.nLength = sizeof(SECURITY_ATTRIBUTES), .lpSecurityDescriptor = &descriptor, .bInheritHandle = FALSE};
    const fs::path temp = long_path(path.parent_path() / std::format(L".aether-{:x}-{:x}", ::GetCurrentProcessId(), ::GetTickCount64() & 0xFFFFFF));
    Handle file(::CreateFileW(temp.c_str(), GENERIC_WRITE, 0, &attributes, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) return io_error("cannot create a file", path, ::GetLastError());
    DWORD written = 0;
    const bool whole = ::WriteFile(file.get(), data.data(), static_cast<DWORD>(data.size()), &written, nullptr) && written == data.size() && ::FlushFileBuffers(file.get());
    const DWORD failed = ::GetLastError();
    file.close();
    // MoveFileW does not replace, and the file keeps its access list.
    if (whole && ::MoveFileW(temp.c_str(), long_path(path).c_str())) return {};
    const DWORD code = whole ? ::GetLastError() : failed;
    ::DeleteFileW(temp.c_str());
    if (code == ERROR_ALREADY_EXISTS || code == ERROR_FILE_EXISTS) return fail(ErrorCode::conflict, "there is such a file already", path.string());
    return io_error("cannot write", path, code);
}

std::chrono::system_clock::time_point system_time(fs::file_time_type time) { return since_1601(time.time_since_epoch().count()); }

Result<std::string> read_file(const fs::path& path, std::size_t max_bytes, Links links) { return read_whole<std::string>(path, max_bytes, links); }
Result<LargeString> read_large_file(const fs::path& path, std::size_t max_bytes, Links links) { return read_whole<LargeString>(path, max_bytes, links); }

Result<void> write_file_atomic(const fs::path& path, std::string_view data, Links follow) {
    if (has_nul(path)) return fail(ErrorCode::invalid_value, "path contains a NUL byte");
    // Follow links by hand so that the file they name is replaced, not the link.
    fs::path target = path;
    for (int links = 0; follow == Links::follow; ++links) {
        std::error_code ec;
        if (fs::symlink_status(target, ec).type() != fs::file_type::symlink) break;
        if (links == 40) return fail(ErrorCode::invalid_value, "too many symbolic links", path.string());
        const fs::path next = fs::read_symlink(target, ec);
        if (ec) return io_error("cannot read link", target, static_cast<DWORD>(ec.value()));
        target = next.is_absolute() ? next : target.parent_path() / next;
    }
    const fs::path full = long_path(target);
    const DWORD attributes = ::GetFileAttributesW(full.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE)) != 0) {
        return fail(ErrorCode::invalid_value, "not a regular file", path.string());
    }
    // A short name of its own, so that a target near the name length limit still works.
    static std::atomic<unsigned> counter{0};
    const fs::path directory = target.has_parent_path() ? target.parent_path() : fs::path(L".");
    const fs::path temp = long_path(directory / std::format(L".aether-{:x}-{:x}-{:x}", ::GetCurrentProcessId(), ::GetTickCount64() & 0xFFFFFF, counter++));
    Handle file(::CreateFileW(temp.c_str(), GENERIC_WRITE | DELETE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) return io_error("cannot create a temporary file", path, ::GetLastError());
    const auto abandon = [&](std::string_view what) {
        const DWORD code = ::GetLastError();
        file.close();
        ::DeleteFileW(temp.c_str());
        return io_error(what, path, code);
    };
    while (!data.empty()) {
        DWORD n = 0;
        if (!::WriteFile(file.get(), data.data(), static_cast<DWORD>(std::min(data.size(), std::size_t{1} << 30)), &n, nullptr)) return abandon("cannot write");
        data.remove_prefix(n);
    }
    if (!::FlushFileBuffers(file.get())) return abandon("cannot sync");
    // An absolute name, as a relative one would be taken from the directory of the file.
    std::error_code ignored;
    fs::path final_name = fs::absolute(full, ignored);
    if (!patiently([&] { return rename_over(file.get(), final_name.native()); })) return abandon("cannot replace");
    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_READONLY) != 0) {
        file.close();
        ::SetFileAttributesW(full.c_str(), attributes);
    }
    return {};
}

}  // namespace aether::platform
