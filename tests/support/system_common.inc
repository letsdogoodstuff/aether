// The part of use_own_folders and the rest that is the same everywhere. Included by system_posix.cpp and
// system_windows.cpp, which give: folder_prefix() ("aether-test-"), temporary_root(), own_process(), process_alive(),
// persons_folder() and set_environment().

namespace {

fs::path own_user_folder() { return temporary_root() / (folder_prefix() + std::to_string(own_process()) + "-user"); }

// The number of the process that a folder's name says, or 0.
long long maker(const std::string& name) {
    const std::string prefix = folder_prefix();
    if (!name.starts_with(prefix)) return 0;
    const std::size_t end = name.find('-', prefix.size());
    if (end == std::string::npos || end == prefix.size() || name.find_first_not_of("0123456789", prefix.size()) != end) return 0;
    return std::stoll(name.substr(prefix.size(), end - prefix.size()));
}

std::vector<std::string> lines_of(const std::string& text) {
    std::vector<std::string> out;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) out.push_back(line);
    return out;
}

}  // namespace

void use_own_folders() {
    std::error_code ec;
    for (fs::directory_iterator it(temporary_root(), ec), end; !ec && it != end; it.increment(ec)) {
        const long long pid = maker(it->path().filename().string());
        std::error_code ignored;
        if (pid > 0 && !process_alive(pid) && !it->is_symlink(ignored) && it->is_directory(ignored)) fs::remove_all(it->path(), ignored);
    }
    fs::create_directory(own_user_folder(), ec);
    set_environment("AETHER_USER_FOLDER", own_user_folder().string().c_str());
}

void remove_own_folders() {
    std::error_code ignored;
    fs::remove_all(own_user_folder(), ignored);
}

std::string persons_allowed_list() {
    static const fs::path folder = persons_folder();  // asked once: a test may change what says where it is
    if (folder.empty()) return {};
    std::ifstream in(folder / "trusted-projects", std::ios::binary);
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

std::string allowed_list_fault(const std::string& before) {
    const std::vector<std::string> was = lines_of(before), is = lines_of(persons_allowed_list());
    // The person, and programs beside this one, may add lines at any time. This program's are those that name a folder it
    // made, or one below where it runs.
    const std::string mine = folder_prefix() + std::to_string(own_process()) + "-";
    std::error_code ec;
    const std::string here = fs::current_path(ec).string();
    std::string out;
    for (const std::string& line : is)
        if (std::ranges::find(was, line) == was.end() && (line.find(mine) != std::string::npos || (!ec && line.starts_with(here))))
            out += "  added: " + line + "\n";
    if (!was.empty() && is.empty()) out += "  the list is gone or empty\n";
    return out;
}

std::vector<fs::path> left_behind() {
    std::vector<fs::path> out;
    std::error_code ec;
    for (fs::directory_iterator it(temporary_root(), ec), end; !ec && it != end; it.increment(ec))
        if (maker(it->path().filename().string()) == own_process() && it->path() != own_user_folder()) out.push_back(it->path());
    return out;
}
