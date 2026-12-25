#pragma once

// Textures by what they were made from (TextureData::key), so that one image used by many models is decoded, encoded,
// cached and held once. Bytes are held by the models that use them and by no one else: the store only finds them again,
// in memory or in "<key>.aetex" beside the cooked models. Thread-safe.

#include <atomic>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "aether/assets/types.h"
#include "aether/core/error.h"
#include "aether/platform/files.h"
#include "bake.h"

namespace aether::assets {

inline constexpr std::string_view kTextureSuffix = ".aetex";

struct StoredTexture {
    TextureData texture;  // name and sampling as the first user had them
    TextureStatistics statistics;
};

class TextureStore {
public:
    // `directory`: where the files are; empty keeps everything in memory only.
    explicit TextureStore(std::filesystem::path directory = {}, platform::Links links = platform::Links::follow)
        : directory_(std::move(directory)), links_(links) {}
    platform::Links links() const { return links_; }

    // The texture of `key`: the encoded one if there is one, else the rgba8 one. `make` is called if neither is there; who
    // asks while another is making it waits for that one. It must not use the job system.
    using Make = std::function<Result<StoredTexture>()>;
    Result<StoredTexture> get(const std::string& key, const Make& make);
    // The same for a reduced picture, which is held apart and never filed.
    Result<StoredTexture> get_reduced(const std::string& key, const Make& make);
    // Only what is there already.
    std::optional<StoredTexture> find(const std::string& key);
    // Whether nothing has to be decoded for `key`.
    bool known(const std::string& key);

    // The final form of `texture` (encoded, or rgba8 that stays so): remembered and written to its file. On return
    // `texture` shares the bytes of whoever was first.
    Result<void> keep_final(TextureData& texture);
    // The file holding the final form, if there is one.
    std::filesystem::path file_of(const std::string& key) const;
    bool filed(const std::string& key) const;

    // Counts what went into the cache; true when so much did that it is time to trim it (which lists every file, and so
    // must not follow every write).
    bool due_for_trim(std::uint64_t written, std::uint64_t limit) {
        if (limit == 0 || (written_ += written) < limit / 16) return false;
        written_ = 0;
        return true;
    }

private:
    struct Entry {
        std::mutex mutex;  // held while the texture is made or read
        TextureData meta;  // without bytes
        TextureStatistics statistics;
        std::weak_ptr<const MipChain::Levels> levels;
        bool made = false, final_form = false;
    };
    std::shared_ptr<Entry> entry(const std::string& key);
    std::optional<StoredTexture> find_locked(Entry& e, const std::string& key);

    const std::filesystem::path directory_;
    const platform::Links links_;
    std::atomic<std::uint64_t> written_ = 0;
    std::mutex mutex_;
    std::map<std::string, std::shared_ptr<Entry>> entries_;
};

// Whether decoding `bytes` to eight bits loses something (texture.cpp).
bool reduced_precision(std::string_view bytes);

// The file's form (cooked.cpp).
platform::LargeString write_texture(const TextureData& texture, const TextureStatistics& statistics);
Result<StoredTexture> read_texture(std::string_view bytes, const std::string& key);

}  // namespace aether::assets
