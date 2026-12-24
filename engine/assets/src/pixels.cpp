#include "aether/assets/pixels.h"

#include <chrono>
#include <deque>
#include <map>
#include <stop_token>
#include <thread>
#include <utility>

#include "aether/assets/cooked.h"
#include "aether/platform/files.h"
#include "store.h"

namespace aether::assets {

class Pixels::Reader {
public:
    static Reader& get() {
        static Reader reader;
        return reader;
    }
    void push(std::weak_ptr<Pixels> what) {
        {
            const std::lock_guard lock(mutex_);
            queue_.push_back(std::move(what));
        }
        work_.notify_one();
    }

private:
    void run(const std::stop_token& stop) {
        using Clock = std::chrono::steady_clock;
        Clock::time_point next{};
        std::unique_lock lock(mutex_);
        while (work_.wait(lock, stop, [&] { return !queue_.empty(); })) {
            // The pause that the previous file has earned.
            if (work_.wait_until(lock, stop, next, [] { return false; }) || stop.stop_requested()) return;
            const std::shared_ptr<Pixels> what = queue_.front().lock();
            queue_.pop_front();
            if (!what) continue;  // the model is gone
            lock.unlock();
            std::error_code ec;
            const auto size = std::filesystem::file_size(what->file_, ec);
            const Clock::time_point start = Clock::now();
            what->read();
            next = start + std::chrono::duration_cast<Clock::duration>(
                               std::chrono::duration<double>(ec ? 0.0 : static_cast<double>(size) / kReadBytesPerSecond));
            lock.lock();
        }
    }

    std::mutex mutex_;
    std::condition_variable_any work_;
    std::deque<std::weak_ptr<Pixels>> queue_;
    std::jthread thread_{[this](const std::stop_token& stop) { run(stop); }};
};

Pixels::Pixels(std::filesystem::path cooked, std::string key, std::shared_ptr<const Textures> textures)
    : file_(std::move(cooked)), key_(std::move(key)), kept_(std::move(textures)), held_(kept_) {
    for (const TextureData& t : *kept_) {
        hashes_.push_back(t.content_hash);
        std::error_code ec;
        const auto own = file_.parent_path() / (t.key + std::string(kTextureSuffix));
        if (!t.key.empty() && std::filesystem::exists(own, ec)) own_files_.push_back(own);
    }
}

void Pixels::detach(Model& model, std::filesystem::path cooked, std::string key) {
    Textures described;
    described.reserve(model.textures.size());
    for (const TextureData& t : model.textures) {
        TextureData d{.name = t.name, .usage = t.usage, .format = t.format, .srgb = t.srgb, .wrap_u = t.wrap_u, .wrap_v = t.wrap_v,
                      .nearest = t.nearest, .alpha_cutoff = t.alpha_cutoff, .mips = {}, .content_hash = t.content_hash, .key = t.key};
        d.mips.reserve(t.mips.size());
        for (const Mip& mip : t.mips) d.mips.push_back({mip.width, mip.height, {}});
        described.push_back(std::move(d));
    }
    auto full = std::make_shared<const Textures>(std::exchange(model.textures, std::move(described)));
    model.pixels = std::make_shared<Pixels>(std::move(cooked), std::move(key), std::move(full));
}

std::shared_ptr<const Pixels::Textures> Pixels::get_locked() {
    if (kept_) return kept_;
    if (auto held = held_.lock()) return held;
    if (failure_.empty() && !reading_) {
        reading_ = true;  // however many ask, it is read once
        Reader::get().push(weak_from_this());
    }
    return nullptr;
}

std::shared_ptr<const Pixels::Textures> Pixels::get() {
    const std::lock_guard lock(mutex_);
    return get_locked();
}

std::shared_ptr<const Pixels::Textures> Pixels::wait() {
    std::unique_lock lock(mutex_);
    for (;;) {
        if (auto textures = get_locked()) return textures;
        if (!failure_.empty()) return nullptr;
        arrived_.wait(lock);
    }
}

void Pixels::uploaded() {
    std::shared_ptr<const Textures> drop;  // freed outside the lock
    const std::lock_guard lock(mutex_);
    drop.swap(kept_);
}

std::string Pixels::failure() const {
    const std::lock_guard lock(mutex_);
    return failure_;
}

bool Pixels::in_memory() const {
    const std::lock_guard lock(mutex_);
    return !held_.expired();
}

void Pixels::fail_locked(std::string why) {
    failure_ = std::move(why);
    lost_ = true;
}

void Pixels::check() {
    const std::lock_guard lock(mutex_);
    std::error_code ec;
    if (!failure_.empty() || reading_ || !held_.expired()) return;
    if (!std::filesystem::exists(file_, ec) && !ec) return fail_locked("the cooked file is gone");
    for (const auto& own : own_files_) {
        if (!std::filesystem::exists(own, ec) && !ec) return fail_locked("a cooked texture file is gone");
    }
}

// The textures that have their own files. One file is read once however many models are asking for it at a time: only
// this thread reads, and what is still held somewhere is taken from there.
std::string Pixels::fill(Textures& textures) const {
    static std::map<std::string, std::weak_ptr<const MipChain::Levels>> held;
    for (TextureData& t : textures) {
        const MipChain& mips = t.mips;
        if (mips.empty() || !mips[0].bytes.empty()) continue;
        const auto own = file_.parent_path() / (t.key + std::string(kTextureSuffix));
        std::weak_ptr<const MipChain::Levels>& known = held[own.string()];
        if (auto levels = known.lock()) {
            t.mips = MipChain::of(std::move(levels));
            continue;
        }
        auto bytes = platform::read_large_file(own);
        if (!bytes) return "a cooked texture file cannot be read: " + bytes.error().front().message;
        auto read = read_texture(*bytes, t.key);
        if (!read) return "a cooked texture file is damaged";
        std::error_code ec;
        std::filesystem::last_write_time(own, std::filesystem::file_time_type::clock::now(), ec);  // recently used
        t.mips = std::move(read->texture.mips);
        known = t.mips.share();
    }
    return {};
}

void Pixels::read() {
    std::shared_ptr<const Textures> textures;
    std::string why;
    try {
        auto bytes = platform::read_large_file(file_);
        if (!bytes) {
            why = "the cooked file cannot be read: " + bytes.error().front().message;
        } else {
            auto cooked = read_cooked(*bytes);
            if (cooked) why = fill(cooked->model.textures);
            bool same = why.empty() && cooked && cooked->key == key_ && cooked->model.textures.size() == hashes_.size();
            for (std::size_t i = 0; same && i < hashes_.size(); ++i) same = cooked->model.textures[i].content_hash == hashes_[i];
            if (same) {
                textures = std::make_shared<const Textures>(std::move(cooked->model.textures));
                std::error_code ec;
                std::filesystem::last_write_time(file_, std::filesystem::file_time_type::clock::now(), ec);  // recently used
            } else if (why.empty()) {
                why = "the cooked file is damaged";
            }
        }
    } catch (const std::exception& e) {
        why = std::string("reading the cooked file failed: ") + e.what();
    }
    {
        const std::lock_guard lock(mutex_);
        reading_ = false;
        if (textures) {
            kept_ = textures;
            held_ = textures;
            ++reads_;
        } else {
            fail_locked(std::move(why));
        }
    }
    arrived_.notify_all();
}

}  // namespace aether::assets
