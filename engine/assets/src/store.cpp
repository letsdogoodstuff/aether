#include "store.h"

#include <system_error>

#include "aether/platform/files.h"

namespace aether::assets {
namespace {

TextureData without_levels(const TextureData& t) {
    TextureData out{.name = t.name, .usage = t.usage, .format = t.format, .srgb = t.srgb, .wrap_u = t.wrap_u,
                    .wrap_v = t.wrap_v, .nearest = t.nearest, .alpha_cutoff = t.alpha_cutoff, .mips = {},
                    .content_hash = t.content_hash, .key = t.key};
    return out;
}

}  // namespace

std::shared_ptr<TextureStore::Entry> TextureStore::entry(const std::string& key) {
    const std::lock_guard lock(mutex_);
    std::shared_ptr<Entry>& e = entries_[key];
    if (!e) e = std::make_shared<Entry>();
    return e;
}

std::filesystem::path TextureStore::file_of(const std::string& key) const {
    return directory_.empty() || key.empty() ? std::filesystem::path{} : directory_ / (key + std::string(kTextureSuffix));
}

bool TextureStore::filed(const std::string& key) const {
    std::error_code ec;
    const auto file = file_of(key);
    return !file.empty() && std::filesystem::exists(file, ec);
}

std::optional<StoredTexture> TextureStore::find_locked(Entry& e, const std::string& key) {
    if (auto levels = e.levels.lock(); levels && e.final_form) {
        StoredTexture out{e.meta, e.statistics};
        out.texture.mips = MipChain::of(std::move(levels));
        return out;
    }
    if (filed(key)) {
        const auto file = file_of(key);
        if (auto bytes = platform::read_large_file(file, std::size_t{1} << 30, links_)) {
            if (auto read = read_texture(*bytes, key)) {
                e.meta = without_levels(read->texture);
                e.statistics = read->statistics;
                e.levels = read->texture.mips.share();
                e.made = e.final_form = true;
                std::error_code ec;
                std::filesystem::last_write_time(file, std::filesystem::file_time_type::clock::now(), ec);  // recently used
                return std::move(*read);
            }
        }
        std::error_code ec;
        std::filesystem::remove(file, ec);  // unreadable: make it again
    }
    if (auto levels = e.levels.lock()) {
        StoredTexture out{e.meta, e.statistics};
        out.texture.mips = MipChain::of(std::move(levels));
        return out;
    }
    return std::nullopt;
}

std::optional<StoredTexture> TextureStore::find(const std::string& key) {
    const auto e = entry(key);
    const std::lock_guard lock(e->mutex);
    return find_locked(*e, key);
}

bool TextureStore::known(const std::string& key) {
    const auto e = entry(key);
    const std::lock_guard lock(e->mutex);
    return !e->levels.expired() || filed(key);
}

Result<StoredTexture> TextureStore::get(const std::string& key, const Make& make) {
    const auto e = entry(key);
    const std::lock_guard lock(e->mutex);
    if (auto found = find_locked(*e, key)) return std::move(*found);
    auto made = make();
    if (!made) return made;
    made->texture.key = key;
    e->meta = without_levels(made->texture);
    e->statistics = made->statistics;
    e->levels = made->texture.mips.share();
    e->made = true;
    e->final_form = false;
    return made;
}

Result<StoredTexture> TextureStore::get_reduced(const std::string& key, const Make& make) {
    auto made = get(key + "~reduced", make);
    // It stands for the same image as the full one until the encoder has come.
    if (made) made->texture.key = key;
    return made;
}

Result<void> TextureStore::keep_final(TextureData& texture) {
    if (texture.key.empty()) return {};
    const auto e = entry(texture.key);
    const std::lock_guard lock(e->mutex);
    if (auto levels = e->levels.lock(); levels && e->final_form) {
        texture.mips = MipChain::of(std::move(levels));
        texture.format = e->meta.format;
    } else {
        if (!e->made) e->statistics = TextureStatistics{};
        e->meta = without_levels(texture);
        e->levels = texture.mips.share();
        e->made = e->final_form = true;
    }
    const auto file = file_of(texture.key);
    if (file.empty() || filed(texture.key)) return {};
    if (auto written = platform::write_file_atomic(file, write_texture(texture, e->statistics), links_); !written) {
        return std::unexpected(std::move(written.error()));
    }
    return {};
}

}  // namespace aether::assets
