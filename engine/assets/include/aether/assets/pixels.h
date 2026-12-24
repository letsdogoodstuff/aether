// The texel bytes of a published model whose cooked file is in the cache. They are dropped once
// uploaded and read from that file again by whoever needs them next: another renderer, a new device.
//
// Thread-safe. Reading happens on one thread for the whole process, one file at a time and no faster
// than kReadBytesPerSecond, because a CPU that moves much memory slows the GPU (validation.md).
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "aether/assets/types.h"

namespace aether::assets {

// Of cooked files. Reading, checking and parsing move several bytes for each byte of a file.
inline constexpr double kReadBytesPerSecond = 1e9;

class Pixels : public std::enable_shared_from_this<Pixels> {
public:
    using Textures = std::vector<TextureData>;

    // Takes the texel bytes out of `model`, which keeps every other field, sizes of mips included.
    // `cooked` must hold the model under `key`.
    static void detach(Model& model, std::filesystem::path cooked, std::string key);

    // The textures with their bytes if they are in memory. Otherwise null, and unless failure() says
    // why not, they are being read: ask again. Never blocks on the file.
    std::shared_ptr<const Textures> get();
    // The same, after the read. Null only if it failed.
    std::shared_ptr<const Textures> wait();
    // Somebody has copied them to the GPU. Whoever else still holds them keeps them alive.
    void uploaded();

    std::string failure() const;  // why they cannot be had; empty if they can
    bool lost() const { return lost_.load(); }
    // Notices a cooked file that is gone, without reading it, unless the bytes are in memory anyway.
    void check();

    bool in_memory() const;
    std::uint64_t reads() const { return reads_.load(); }

    Pixels(std::filesystem::path cooked, std::string key, std::shared_ptr<const Textures> textures);

private:
    class Reader;
    std::shared_ptr<const Textures> get_locked();
    void read();  // on the reader's thread
    std::string fill(Textures& textures) const;  // there too; why not, if it cannot
    void fail_locked(std::string why);

    const std::filesystem::path file_;
    const std::string key_;
    std::vector<std::string> hashes_;  // of the textures, to know them again
    std::vector<std::filesystem::path> own_files_;  // of those textures that have one
    mutable std::mutex mutex_;
    std::condition_variable arrived_;
    std::shared_ptr<const Textures> kept_;  // until uploaded() the first time, and after each read
    std::weak_ptr<const Textures> held_;
    bool reading_ = false;
    std::string failure_;
    std::atomic<bool> lost_ = false;
    std::atomic<std::uint64_t> reads_ = 0;
};

}  // namespace aether::assets
