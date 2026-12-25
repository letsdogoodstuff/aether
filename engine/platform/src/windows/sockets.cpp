#include "aether/platform/sockets.h"

#include "win.h"

#include <afunix.h>
#include <aclapi.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <format>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

// Windows 10 has Unix sockets since version 1803: https://devblogs.microsoft.com/commandline/af_unix-comes-to-windows/
// It has no datagrams, no socketpair and no passing of handles, none of which we need, and tells the ID of the peer's process.

namespace aether::platform {
namespace {

void start_sockets() {
    // Never cleaned up: the system does so with the process.
    static const int started = [] {
        WSADATA data{};
        return ::WSAStartup(MAKEWORD(2, 2), &data);
    }();
    (void)started;
}

bool address_of(const std::filesystem::path& path, sockaddr_un& address) {
    address.sun_family = AF_UNIX;
    // The system takes the bytes for UTF-8.
    const std::u8string text = path.u8string();
    if (text.size() > max_socket_path()) {
        ::WSASetLastError(WSAENAMETOOLONG);
        return false;
    }
    std::memcpy(address.sun_path, text.data(), text.size());
    return true;
}

SOCKET large_socket(int socket) { return static_cast<SOCKET>(static_cast<std::intptr_t>(socket)); }
int small_socket(SOCKET socket) { return socket == INVALID_SOCKET ? -1 : static_cast<int>(socket); }

SOCKET make() {
    start_sockets();
    return ::WSASocketW(AF_UNIX, SOCK_STREAM, 0, nullptr, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
}

int failed(SOCKET socket) {
    const int code = ::WSAGetLastError();
    ::closesocket(socket);
    ::WSASetLastError(code);
    return -1;
}

// The ID of a user, as bytes that can be compared.
std::vector<std::byte> user_of(HANDLE process) {
    HANDLE opened = nullptr;
    if (!::OpenProcessToken(process, TOKEN_QUERY, &opened)) return {};
    const Handle token(opened);
    DWORD size = 0;
    ::GetTokenInformation(token.get(), TokenUser, nullptr, 0, &size);
    std::vector<std::byte> bytes(size);
    if (!::GetTokenInformation(token.get(), TokenUser, bytes.data(), size, &size)) return {};
    const PSID sid = reinterpret_cast<const TOKEN_USER*>(bytes.data())->User.Sid;
    const auto* first = static_cast<const std::byte*>(sid);
    return {first, first + ::GetLengthSid(sid)};
}

int loopback(sockaddr_storage& out, std::uint16_t port, bool six) {
    out = {};
    if (six) {
        auto& a = reinterpret_cast<sockaddr_in6&>(out);
        a.sin6_family = AF_INET6;
        a.sin6_addr = in6addr_loopback;
        a.sin6_port = ::htons(port);
        return sizeof(a);
    }
    auto& a = reinterpret_cast<sockaddr_in&>(out);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    a.sin_port = ::htons(port);
    return sizeof(a);
}

SOCKET make_tcp(int family) {
    start_sockets();
    return ::WSASocketW(family, SOCK_STREAM, IPPROTO_TCP, nullptr, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
}

void prepare_tcp(SOCKET socket) {
    const BOOL on = TRUE;
    ::setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&on), sizeof(on));
    u_long never = 1;
    ::ioctlsocket(socket, static_cast<long>(FIONBIO), &never);
}

}  // namespace

namespace {

int listen_at(sockaddr_storage address, int size, std::uint16_t& port, bool six) {
    const SOCKET socket = make_tcp(address.ss_family);
    if (socket == INVALID_SOCKET) return -1;
    // Nobody else may take the port while we have it.
    const BOOL on = TRUE;
    ::setsockopt(socket, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&on), sizeof(on));
    if (::bind(socket, reinterpret_cast<const sockaddr*>(&address), size) != 0 || ::listen(socket, 128) != 0 ||
        ::getsockname(socket, reinterpret_cast<sockaddr*>(&address), &size) != 0) {
        return failed(socket);
    }
    port = ::ntohs(six ? reinterpret_cast<const sockaddr_in6&>(address).sin6_port : reinterpret_cast<const sockaddr_in&>(address).sin_port);
    set_waiting(small_socket(socket), false);
    return small_socket(socket);
}

}  // namespace

int listen_loopback(std::uint16_t& port, bool six) {
    sockaddr_storage address{};
    const int size = loopback(address, port, six);
    return listen_at(address, size, port, six);
}

int listen_open(std::uint16_t& port, bool six) {
    sockaddr_storage address{};
    const int size = loopback(address, port, six);
    if (six) reinterpret_cast<sockaddr_in6&>(address).sin6_addr = in6addr_any;
    else reinterpret_cast<sockaddr_in&>(address).sin_addr.s_addr = ::htonl(INADDR_ANY);
    return listen_at(address, size, port, six);
}

int connect_address(const std::string& text, std::uint16_t port) {
    sockaddr_storage address{};
    int size = 0;
    if (auto& four = reinterpret_cast<sockaddr_in&>(address); ::inet_pton(AF_INET, text.c_str(), &four.sin_addr) == 1) {
        four.sin_family = AF_INET;
        four.sin_port = ::htons(port);
        size = sizeof(four);
    } else if (auto& six = reinterpret_cast<sockaddr_in6&>(address); ::inet_pton(AF_INET6, text.c_str(), &six.sin6_addr) == 1) {
        six.sin6_family = AF_INET6;
        six.sin6_port = ::htons(port);
        size = sizeof(six);
    } else {
        return -1;
    }
    const SOCKET socket = make_tcp(address.ss_family);
    if (socket == INVALID_SOCKET) return -1;
    prepare_tcp(socket);
    if (::connect(socket, reinterpret_cast<const sockaddr*>(&address), size) == 0 || ::WSAGetLastError() == WSAEWOULDBLOCK) return small_socket(socket);
    return failed(socket);
}

std::vector<Interface> interfaces() {
    std::vector<Interface> out;
    start_sockets();
    ULONG size = 1 << 15;
    std::vector<unsigned char> memory;
    ULONG code = ERROR_BUFFER_OVERFLOW;
    for (int i = 0; i < 3 && code == ERROR_BUFFER_OVERFLOW; ++i) {
        memory.resize(size);
        code = ::GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, nullptr,
                                      reinterpret_cast<IP_ADAPTER_ADDRESSES*>(memory.data()), &size);
    }
    if (code != NO_ERROR) return out;
    for (const auto* adapter = reinterpret_cast<const IP_ADAPTER_ADDRESSES*>(memory.data()); adapter; adapter = adapter->Next) {
        if (adapter->OperStatus != IfOperStatusUp || adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        // Plain letters are all that is compared with it.
        Interface found;
        for (const wchar_t* c = adapter->FriendlyName; c && *c; ++c) found.name += *c < 128 ? static_cast<char>(*c) : '?';
        for (const auto* one = adapter->FirstUnicastAddress; one; one = one->Next) {
            const sockaddr* const address = one->Address.lpSockaddr;
            char text[INET6_ADDRSTRLEN] = {};
            if (address->sa_family == AF_INET) {
                const auto& a = reinterpret_cast<const sockaddr_in*>(address)->sin_addr;
                if ((::ntohl(a.s_addr) >> 16) != 0xa9fe) ::inet_ntop(AF_INET, &a, text, sizeof(text));
            } else if (address->sa_family == AF_INET6) {
                const auto& a = reinterpret_cast<const sockaddr_in6*>(address)->sin6_addr;
                if (!IN6_IS_ADDR_LINKLOCAL(&a)) ::inet_ntop(AF_INET6, &a, text, sizeof(text));
            }
            if (text[0]) found.addresses.emplace_back(text);
        }
        if (!found.addresses.empty()) out.push_back(std::move(found));
    }
    return out;
}

std::vector<std::string> local_addresses() {
    std::vector<std::string> out;
    for (Interface& one : interfaces()) std::ranges::move(one.addresses, std::back_inserter(out));
    return out;
}

std::string local_of(int socket) {
    sockaddr_storage at{};
    int size = sizeof(at);
    char text[INET6_ADDRSTRLEN] = {};
    if (::getsockname(large_socket(socket), reinterpret_cast<sockaddr*>(&at), &size) != 0) return {};
    if (at.ss_family == AF_INET) ::inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(&at)->sin_addr, text, sizeof(text));
    else if (at.ss_family == AF_INET6) ::inet_ntop(AF_INET6, &reinterpret_cast<sockaddr_in6*>(&at)->sin6_addr, text, sizeof(text));
    return text;
}

int connect_loopback(std::uint16_t port, bool six) {
    sockaddr_storage address{};
    const int size = loopback(address, port, six);
    const SOCKET socket = make_tcp(address.ss_family);
    if (socket == INVALID_SOCKET) return -1;
    prepare_tcp(socket);
    if (::connect(socket, reinterpret_cast<const sockaddr*>(&address), size) == 0 || ::WSAGetLastError() == WSAEWOULDBLOCK) return small_socket(socket);
    return failed(socket);
}

int accept_tcp(int listener, std::string* from) {
    sockaddr_storage who{};
    int size = sizeof(who);
    const SOCKET socket = ::accept(large_socket(listener), reinterpret_cast<sockaddr*>(&who), &size);
    if (socket == INVALID_SOCKET) return -1;
    if (from) {
        char text[INET6_ADDRSTRLEN] = {};
        if (who.ss_family == AF_INET) {
            ::inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(&who)->sin_addr, text, sizeof(text));
        } else if (who.ss_family == AF_INET6) {
            in6_addr address = reinterpret_cast<sockaddr_in6*>(&who)->sin6_addr;
            if (IN6_IS_ADDR_V4MAPPED(&address)) {
                ::inet_ntop(AF_INET, &address.s6_addr[12], text, sizeof(text));
            } else {
                for (int i = 8; i < 16; ++i) address.s6_addr[i] = 0;
                ::inet_ntop(AF_INET6, &address, text, sizeof(text));
            }
        }
        *from = text;
    }
    ::SetHandleInformation(reinterpret_cast<HANDLE>(socket), HANDLE_FLAG_INHERIT, 0);
    prepare_tcp(socket);
    return small_socket(socket);
}

bool connect_failed(int socket) {
    int error = 0;
    int size = sizeof(error);
    return ::getsockopt(large_socket(socket), SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &size) != 0 || error != 0;
}

bool runs_as_us(unsigned long process) {
    if (process == ::GetCurrentProcessId()) return true;
    const Handle other(::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process));
    if (!other) return false;
    const auto theirs = user_of(other.get());
    return !theirs.empty() && theirs == user_of(::GetCurrentProcess());
}

std::size_t max_socket_path() { return sizeof(sockaddr_un::sun_path) - 1; }

// The user's own folder, which the system closes to others. The same in every kind of session, unlike the folder for temporary files.
std::filesystem::path runtime_directory() {
    static const std::filesystem::path directory = [] {
        PWSTR text = nullptr;
        std::filesystem::path base;
        if (::SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &text) == S_OK) base = text;
        ::CoTaskMemFree(text);
        return base.empty() ? std::filesystem::temp_directory_path() / L"aether" : base / L"Aether";
    }();
    return directory;
}

bool make_private_directory(const std::filesystem::path& directory) {
    return ::CreateDirectoryW(long_path(directory).c_str(), nullptr) || ::GetLastError() == ERROR_ALREADY_EXISTS;
}

bool is_private_directory(const std::filesystem::path& directory) {
    const DWORD attributes = ::GetFileAttributesW(long_path(directory).c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0 || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) return false;
    // Nobody may write there but the user, the system and administrators, who can do everything anyway.
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    PACL list = nullptr;
    if (::GetNamedSecurityInfoW(directory.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &list, nullptr, &descriptor) != ERROR_SUCCESS) return false;
    const std::unique_ptr<void, decltype(&::LocalFree)> owned(descriptor, &::LocalFree);
    if (!list) return false;  // open to everybody
    const auto us = user_of(::GetCurrentProcess());
    if (us.empty()) return false;
    for (DWORD i = 0; i < list->AceCount; ++i) {
        void* entry = nullptr;
        if (!::GetAce(list, i, &entry)) return false;
        const auto* const header = static_cast<const ACE_HEADER*>(entry);
        if (header->AceType == ACCESS_DENIED_ACE_TYPE) continue;
        if (header->AceType != ACCESS_ALLOWED_ACE_TYPE) return false;
        auto* const allowed = static_cast<ACCESS_ALLOWED_ACE*>(entry);
        const PSID sid = &allowed->SidStart;
        const auto* const first = static_cast<const std::byte*>(sid);
        const bool trusted = ::IsWellKnownSid(sid, WinLocalSystemSid) || ::IsWellKnownSid(sid, WinBuiltinAdministratorsSid) ||
                             ::IsWellKnownSid(sid, WinCreatorOwnerSid) || std::vector<std::byte>(first, first + ::GetLengthSid(sid)) == us;
        if (!trusted && (allowed->Mask & (FILE_WRITE_DATA | FILE_APPEND_DATA | DELETE | WRITE_DAC | WRITE_OWNER | GENERIC_WRITE | GENERIC_ALL)) != 0) return false;
    }
    return true;
}

int listen_local(const std::filesystem::path& path) {
    sockaddr_un address{};
    if (!address_of(path, address)) return -1;
    const SOCKET socket = make();
    if (socket == INVALID_SOCKET) return -1;
    ::DeleteFileW(path.c_str());
    // The file gets the rights of its directory; connecting needs the right to write it. Who connects is asked besides (is_same_user).
    if (::bind(socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 || ::listen(socket, 64) != 0) return failed(socket);
    set_waiting(small_socket(socket), false);
    return small_socket(socket);
}

int accept_local(int listener) {
    const SOCKET socket = ::accept(large_socket(listener), nullptr, nullptr);
    if (socket == INVALID_SOCKET) return -1;
    ::SetHandleInformation(reinterpret_cast<HANDLE>(socket), HANDLE_FLAG_INHERIT, 0);
    set_waiting(small_socket(socket), false);
    return small_socket(socket);
}

int connect_local(const std::filesystem::path& path) {
    sockaddr_un address{};
    if (!address_of(path, address)) return -1;
    const SOCKET socket = make();
    if (socket == INVALID_SOCKET) return -1;
    return ::connect(socket, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) == 0 ? small_socket(socket) : failed(socket);
}

bool join_local(int& a, int& b) {
    static std::atomic<unsigned> counter{0};
    const std::filesystem::path directory = runtime_directory();
    if (!make_private_directory(directory)) return false;
    const std::filesystem::path path = directory / std::format(L"pair-{:x}-{:x}", ::GetCurrentProcessId(), counter++);
    const int listener = listen_local(path);
    if (listener < 0) return false;
    const int one = connect_local(path);
    // Accepting does not wait here, but the connection is there once connect_local has returned.
    const int other = one < 0 ? -1 : accept_local(listener);
    close_socket(listener);
    ::DeleteFileW(path.c_str());
    if (other < 0 || !is_same_user(other)) {
        close_socket(one);
        close_socket(other);
        return false;
    }
    set_waiting(one, false);
    a = one;
    b = other;
    return true;
}

void set_waiting(int socket, bool waits) {
    u_long never = waits ? 0 : 1;
    ::ioctlsocket(large_socket(socket), static_cast<long>(FIONBIO), &never);
}

bool is_same_user(int socket) {
    ULONG process = 0;
    DWORD size = 0;
    return ::WSAIoctl(large_socket(socket), SIO_AF_UNIX_GETPEERPID, nullptr, 0, &process, sizeof(process), &size, nullptr, nullptr) == 0 && runs_as_us(process);
}

void close_socket(int socket) {
    if (socket >= 0) ::closesocket(large_socket(socket));
}

// The system takes all of one call as soon as it has room for any, however much that is. In parts, a peer that does not read is noticed.
std::ptrdiff_t send_some(int socket, std::string_view bytes) {
    return ::send(large_socket(socket), bytes.data(), static_cast<int>(std::min(bytes.size(), std::size_t{1} << 16)), 0);
}

std::ptrdiff_t receive_some(int socket, std::span<char> into) {
    return ::recv(large_socket(socket), into.data(), static_cast<int>(std::min(into.size(), std::size_t{1} << 30)), 0);
}

bool hung_up(int socket) {
    // WSAPoll says POLLHUP for a close or a reset, whatever waits to be read.
    WSAPOLLFD entry{large_socket(socket), POLLRDNORM, 0};
    return ::WSAPoll(&entry, 1, 0) > 0 && (entry.revents & (POLLHUP | POLLERR)) != 0;
}

std::ptrdiff_t peek(int socket) {
    WSAPOLLFD entry{large_socket(socket), POLLRDNORM, 0};
    const int ready = ::WSAPoll(&entry, 1, 0);
    if (ready == 0) ::WSASetLastError(WSAEWOULDBLOCK);
    if (ready <= 0) return -1;
    char byte = 0;
    return ::recv(large_socket(socket), &byte, 1, MSG_PEEK);
}

bool again() {
    const int code = ::WSAGetLastError();
    return code == WSAEWOULDBLOCK || code == WSAEINTR;
}
int socket_error() { return ::WSAGetLastError(); }

bool wait_sockets(std::span<Waiting> sockets, int timeout_ms) {
    std::vector<WSAPOLLFD> entries;
    std::vector<Waiting*> meant;  // -1 is no socket to WSAPoll but an error
    entries.reserve(sockets.size());
    for (Waiting& each : sockets) {
        each.ready = false;
        if (each.socket < 0) continue;
        entries.push_back({large_socket(each.socket), static_cast<short>((each.read ? POLLRDNORM : 0) | (each.write ? POLLWRNORM : 0)), 0});
        meant.push_back(&each);
    }
    if (entries.empty()) {
        ::Sleep(timeout_ms < 0 ? INFINITE : static_cast<DWORD>(timeout_ms));
        return true;
    }
    if (::WSAPoll(entries.data(), static_cast<ULONG>(entries.size()), timeout_ms) < 0) return false;
    for (std::size_t i = 0; i < entries.size(); ++i) meant[i]->ready = entries[i].revents != 0;
    return true;
}

}  // namespace aether::platform
