#include "packing.h"

#include <algorithm>
#include <array>
#include <format>

#include "aether/core/error.h"
#include "aether/core/json.h"

namespace aether::nexus {

std::string_view file_name_in(std::string_view text) {
    text = text.substr(0, text.find('#'));
    if (text.starts_with("./")) text.remove_prefix(2);
    if (text.empty() || text.size() > 512 || text.starts_with('/') || text.starts_with("user:") || text.contains("://")) return {};
    if (text.find_first_of("{}%*?\n\"<>|") != std::string_view::npos) return {};
    return text;
}

bool set_aside(const std::vector<std::string>& not_packed, std::string_view name) {
    return std::ranges::any_of(not_packed, [&](std::string_view one) {
        if (one.ends_with('/')) one.remove_suffix(1);
        return name == one || (name.starts_with(one) && name.size() > one.size() && name[one.size()] == '/') || name == std::string(one) + "/";
    });
}

namespace {

// Endings of files that a game reads.
constexpr std::array<std::string_view, 20> kEndings{".glb", ".gltf", ".stl", ".png", ".jpg", ".jpeg", ".hdr", ".exr", ".ktx2", ".wav",
                                                    ".ogg", ".mp3", ".flac", ".ttf", ".otf", ".json", ".txt", ".csv", ".scene", ".ts"};

// The list with `add` in it, as a line of build.json.
std::string line_for(const char* key, std::vector<std::string> list, std::string_view add) {
    list.emplace_back(add);
    Json out = Json::make_array();
    for (const std::string& one : list) out.push(one);
    return std::format("\"{}\": {}", key, write_json(out));
}

}  // namespace

std::optional<Unpacked> unpacked_problem(std::string_view name, const std::vector<std::string>& all, const std::set<std::string>& packed,
                                         const std::vector<std::string>& files, const std::vector<std::string>& not_packed, bool folder_exists) {
    if (set_aside(not_packed, name)) return std::nullopt;
    // The whole line, ready to copy; where the list is too long for that, what to add to it.
    const auto fits = [](std::string line, const std::string& short_of_it) { return line.size() < kMaxErrorText - 8 ? line : short_of_it; };
    const auto either = [&](const std::string& what) {
        return fits(std::format("To pack it, in game/build.json:  {}   If the game is not to have it (it writes it, say):  {}", line_for("files", files, what),
                                line_for("not_packed", not_packed, what)),
                    std::format("In game/build.json, add \"{}\" to \"files\" to pack it, or to \"not_packed\" if the game is not to have it", what));
    };
    const std::string file(name);
    if (std::ranges::binary_search(all, file)) {
        if (packed.contains(file)) return std::nullopt;
        return Unpacked{std::format("\"{}\" is a file of the project that the export would not take along", name), either(file)};
    }
    if (folder_exists && name.contains('/')) {
        const std::string under = name.ends_with('/') ? file : file + "/";
        for (auto it = std::ranges::lower_bound(all, under); it != all.end() && it->starts_with(under); ++it)
            if (!packed.contains(*it) && !set_aside(not_packed, *it))
                return Unpacked{std::format("\"{}\" is a folder of the project, and {} in it would not be taken along", name, *it), either(under)};
        return std::nullopt;
    }
    const std::size_t dot = name.rfind('.'), slash = name.rfind('/');
    const std::size_t begins = slash == std::string_view::npos ? 0 : slash + 1;
    if (dot == std::string_view::npos || dot <= begins || !std::ranges::contains(kEndings, name.substr(dot))) return std::nullopt;
    return Unpacked{std::format("\"{}\" looks like a file, and the project has none of that name", name),
                    fits(std::format("Put the file there; or if the game is not to have it, in game/build.json:  {}", line_for("not_packed", not_packed, name)),
                         std::format("Put the file there; or if the game is not to have it, add \"{}\" to \"not_packed\" in game/build.json", name))};
}

}  // namespace aether::nexus
