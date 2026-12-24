#pragma once

// Clips, the mixer and the output to a device. Nothing here knows of scenes: see sound.h.

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <string_view>
#include <span>
#include <vector>

#include "aether/core/error.h"

namespace aether::audio {

inline constexpr std::uint32_t kRate = 48000;       // of the output
inline constexpr std::size_t kVoices = 256;         // that are heard at once
inline constexpr std::uint32_t kRamp = kRate / 200; // 5 ms: starting mid-clip, stopping and pausing
inline constexpr float kCeiling = 0.98f;            // of the limiter

// A whole clip, 16 bit, at the file's own rate, mono or stereo: 11.5 MB for a minute of stereo at 48 kHz, 10.6 at 44.1.
struct Clip {
    std::vector<std::int16_t> samples;  // interleaved
    std::uint32_t channels = 1;
    std::uint32_t rate = kRate;
    std::uint64_t frames() const { return samples.size() / channels; }
    double seconds() const { return static_cast<double>(frames()) / rate; }
};
// wav, mp3, flac and ogg. More than two channels are mixed down (ogg: the first two are taken).
Result<std::shared_ptr<const Clip>> load_clip(const std::filesystem::path& path);
// Clips made by the engine itself, "asset:step" and so on where a clip is named. Null for a name that is none.
std::shared_ptr<const Clip> builtin_clip(std::string_view name);
std::vector<std::string_view> builtin_clip_names();

// Places in a clip are frames with 32 bits of fraction, so that whoever keeps time without mixing lands on the same one.
std::uint64_t step_of(const Clip& clip, float pitch);  // per output frame

struct Command {
    enum class Type : std::uint8_t { start, update, stop, stop_all, pause, resume, master };
    Type type = Type::stop;
    bool loop = false;
    bool spatial = false;  // the clip is mixed to mono and given to each ear with its gain
    bool ramp_in = false;  // start: the sound was already going, so it must not jump in; else it keeps its attack
    std::uint64_t serial = 0;  // of the voice, never used again
    const Clip* clip = nullptr;
    std::uint64_t position = 0;  // start: see step_of
    std::uint64_t step = 0;
    float left = 0, right = 0;  // master: left is the volume
    std::uint32_t glide = 0;    // update: output frames over which the gains move to these
};

// Adds up voices and limits the sum. No locks and no allocation: one thread at a time calls it.
class Mixer {
public:
    explicit Mixer(float master = 1) : master_(master), master_target_(master) {}
    void apply(const Command& command);
    // Interleaved stereo; `out` holds 2 * frames values.
    void render(float* out, std::size_t frames);
    // Voices that ended since this was last emptied. Their clips may be freed.
    std::span<const std::uint64_t> released() const { return {released_.data(), released_count_}; }
    void forget_released(std::size_t count);
    std::size_t playing() const;
    // Of what render has made: the largest sample before the limiter, and the frames that it turned down.
    float peak_before_limiter() const { return peak_; }
    std::uint64_t limited_frames() const { return limited_; }

private:
    struct Voice {
        const Clip* clip = nullptr;  // null: free
        std::uint64_t serial = 0, position = 0, step = 0;
        std::array<float, 2> gain{}, target{}, delta{};
        std::uint32_t glide = 0;
        bool loop = false, spatial = false, stopping = false;
    };
    void release(Voice& voice);
    void glide_to(Voice& voice, float left, float right, std::uint32_t frames);
    void mix(Voice& voice, float* out, std::size_t frames);

    // Twice the voices that are heard, for those that are still fading out.
    std::array<Voice, 2 * kVoices> voices_{};
    std::array<std::uint64_t, 4 * kVoices> released_{};
    std::size_t released_count_ = 0;
    float master_ = 1, master_target_ = 1;
    float open_ = 1;  // 0 while paused
    bool paused_ = false;
    float limit_ = 1;
    float peak_ = 0;
    std::uint64_t limited_ = 0;
};

// A ring for one writer and one reader, without locks.
template <class T, std::size_t N>
class Ring {
public:
    bool push(const T& value) {
        const std::size_t head = head_.load(std::memory_order_relaxed);
        if (head - tail_.load(std::memory_order_acquire) == N) return false;
        items_[head % N] = value;
        head_.store(head + 1, std::memory_order_release);
        return true;
    }
    bool pop(T& out) {
        const std::size_t tail = tail_.load(std::memory_order_relaxed);
        if (tail == head_.load(std::memory_order_acquire)) return false;
        out = items_[tail % N];
        tail_.store(tail + 1, std::memory_order_release);
        return true;
    }

private:
    std::array<T, N> items_{};
    std::atomic<std::size_t> head_{0}, tail_{0};
};

// Where commands go: a mixer on this thread, or through a queue to one on another. Holds a clip until its voice is over.
class Sink {
public:
    virtual ~Sink() = default;
    virtual void send(const Command& command, std::shared_ptr<const Clip> clip = {}) = 0;
};

// The mixer on the audio thread. send() and collect() are for one other thread; neither side ever waits.
class Output final : public Sink {
public:
    // Opens the default device; with `silent`, miniaudio's null backend, which plays nothing.
    static Result<std::unique_ptr<Output>> open(bool silent = false);
    // For tests: whoever calls render() is the audio thread.
    static std::unique_ptr<Output> without_device();
    ~Output() override;
    void send(const Command& command, std::shared_ptr<const Clip> clip = {}) override;
    // Sends what did not fit and frees the clips of voices that are over.
    void collect();
    std::size_t held() const { return clips_.size(); }
    void render(float* out, std::size_t frames);  // the audio thread's

private:
    Output();
    void tell_released();
    struct Device;
    Mixer mixer_;
    Ring<Command, 4096> commands_;
    Ring<std::uint64_t, 4096> over_;
    std::deque<Command> backlog_;
    std::map<std::uint64_t, std::shared_ptr<const Clip>> clips_;  // by serial
    std::unique_ptr<Device> device_;  // last: stops before the rest goes
};

}  // namespace aether::audio
