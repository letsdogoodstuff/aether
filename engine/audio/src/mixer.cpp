#include <algorithm>
#include <cmath>

#include <miniaudio.h>

#include "aether/audio/mixer.h"

namespace aether::audio {
namespace {
constexpr std::size_t kBlock = 256;
constexpr float kRampStep = 1.0f / kRamp;
constexpr float kRecover = 1.0f / (0.1f * kRate);  // the limiter lets go within about 100 ms
}  // namespace

void Mixer::release(Voice& voice) {
    // There is room: every serial that is here came from a slot, and the list is emptied after each block.
    if (released_count_ < released_.size()) released_[released_count_++] = voice.serial;
    voice.clip = nullptr;
}

void Mixer::forget_released(std::size_t count) {
    count = std::min(count, released_count_);
    std::copy(released_.begin() + static_cast<std::ptrdiff_t>(count), released_.begin() + static_cast<std::ptrdiff_t>(released_count_), released_.begin());
    released_count_ -= count;
}

std::size_t Mixer::playing() const {
    return static_cast<std::size_t>(std::ranges::count_if(voices_, [](const Voice& v) { return v.clip != nullptr; }));
}

void Mixer::glide_to(Voice& voice, float left, float right, std::uint32_t frames) {
    voice.target = {left, right};
    voice.glide = frames;
    if (!frames) voice.gain = voice.target;
    else
        for (std::size_t i = 0; i < 2; ++i) voice.delta[i] = (voice.target[i] - voice.gain[i]) / static_cast<float>(frames);
}

void Mixer::apply(const Command& c) {
    using enum Command::Type;
    if (c.type == pause || c.type == resume) {
        paused_ = c.type == pause;
        return;
    }
    if (c.type == master) {
        master_target_ = c.left;
        return;
    }
    if (c.type == start) {
        auto slot = std::ranges::find(voices_, nullptr, &Voice::clip);
        if (slot == voices_.end()) {
            slot = std::ranges::find(voices_, true, &Voice::stopping);
            if (slot == voices_.end()) slot = voices_.begin();
            release(*slot);
        }
        *slot = {.clip = c.clip, .serial = c.serial, .position = c.position, .step = c.step, .loop = c.loop, .spatial = c.spatial};
        glide_to(*slot, c.left, c.right, c.ramp_in ? kRamp : 0);
        return;
    }
    for (Voice& v : voices_) {
        if (!v.clip || (c.type != stop_all && v.serial != c.serial)) continue;
        if (c.type == update && !v.stopping) {
            v.step = c.step;
            v.loop = c.loop;
            glide_to(v, c.left, c.right, c.glide);
        } else if (c.type != update && paused_ && open_ == 0) {
            release(v);  // silent already, and nothing would fade it out
        } else if (c.type != update && !v.stopping) {
            v.stopping = true;
            glide_to(v, 0, 0, kRamp);
        }
    }
}

void Mixer::mix(Voice& v, float* out, std::size_t frames) {
    const Clip& clip = *v.clip;
    const std::uint64_t length = clip.frames();
    const std::uint64_t end = length << 32;
    const std::int16_t* samples = clip.samples.data();
    const std::size_t channels = clip.channels;
    if (v.position >= end) {
        if (!v.loop) return release(v);
        v.position %= end;
    }
    for (std::size_t f = 0; f < frames; ++f) {
        const std::uint64_t i = v.position >> 32;
        const std::uint64_t j = i + 1 < length ? i + 1 : v.loop ? 0 : i;
        const float t = static_cast<float>(v.position & 0xFFFFFFFFu) * (1.0f / 4294967296.0f);
        const auto at = [&](std::size_t channel) {
            const float a = samples[i * channels + channel], b = samples[j * channels + channel];
            return (a + (b - a) * t) * (1.0f / 32768.0f);
        };
        float left = at(0), right = channels > 1 ? at(1) : left;
        if (v.spatial) left = right = 0.5f * (left + right);
        out[2 * f] += left * v.gain[0];
        out[2 * f + 1] += right * v.gain[1];
        if (v.glide) {
            if (--v.glide) v.gain[0] += v.delta[0], v.gain[1] += v.delta[1];
            else {
                v.gain = v.target;
                if (v.stopping) return release(v);
            }
        }
        v.position += v.step;
        if (v.position >= end) {
            if (!v.loop) return release(v);
            v.position %= end;
        }
    }
}

void Mixer::render(float* out, std::size_t frames) {
    while (frames) {
        const std::size_t n = std::min(frames, kBlock);
        std::fill(out, out + 2 * n, 0.0f);
        // Paused and faded out, nothing moves.
        std::size_t moving = n;
        if (paused_) moving = std::min(n, static_cast<std::size_t>(std::ceil(open_ / kRampStep)));
        if (moving)
            for (Voice& v : voices_)
                if (v.clip) mix(v, out, moving);
        const float glide = (master_target_ - master_) / static_cast<float>(n);
        for (std::size_t f = 0; f < n; ++f) {
            master_ += glide;
            open_ = std::clamp(open_ + (paused_ ? -kRampStep : kRampStep), 0.0f, 1.0f);
            float& left = out[2 * f];
            float& right = out[2 * f + 1];
            left *= master_ * open_;
            right *= master_ * open_;
            const float peak = std::max(std::abs(left), std::abs(right));
            peak_ = std::max(peak_, peak);
            limit_ += (1 - limit_) * kRecover;
            if (peak * limit_ > kCeiling) limit_ = kCeiling / peak;
            if (limit_ < 0.999f) ++limited_;
            left *= limit_;
            right *= limit_;
        }
        master_ = master_target_;
        out += 2 * n;
        frames -= n;
    }
}

struct Output::Device {
    ma_context context{};
    ma_device device{};
    bool has_context = false, has_device = false;
    ~Device() {
        if (has_device) ma_device_uninit(&device);
        if (has_context) ma_context_uninit(&context);
    }
};

Output::Output() = default;
Output::~Output() = default;

std::unique_ptr<Output> Output::without_device() { return std::unique_ptr<Output>(new Output); }

Result<std::unique_ptr<Output>> Output::open(bool silent) {
    std::unique_ptr<Output> out = without_device();
    auto device = std::make_unique<Device>();
    const ma_backend null = ma_backend_null;
    if (ma_context_init(silent ? &null : nullptr, silent ? 1 : 0, nullptr, &device->context) != MA_SUCCESS)
        return fail(ErrorCode::capability_missing, "no audio system is available");
    device->has_context = true;
    ma_device_config config = ma_device_config_init(ma_device_type_playback);
    config.playback.format = ma_format_f32;
    config.playback.channels = 2;
    config.sampleRate = kRate;
    config.pUserData = out.get();
    config.dataCallback = [](ma_device* d, void* to, const void*, ma_uint32 frames) {
        static_cast<Output*>(d->pUserData)->render(static_cast<float*>(to), frames);
    };
    if (ma_device_init(&device->context, &config, &device->device) != MA_SUCCESS) return fail(ErrorCode::capability_missing, "the audio device cannot be opened");
    device->has_device = true;
    if (ma_device_start(&device->device) != MA_SUCCESS) return fail(ErrorCode::capability_missing, "the audio device cannot be started");
    out->device_ = std::move(device);
    return out;
}

void Output::tell_released() {
    std::size_t told = 0;
    for (const std::uint64_t serial : mixer_.released()) {
        if (!over_.push(serial)) break;
        ++told;
    }
    mixer_.forget_released(told);
}

void Output::render(float* out, std::size_t frames) {
    Command command;
    // While the other side has yet to hear of voices that ended, commands wait: no end may be forgotten.
    for (tell_released(); mixer_.released().size() < kVoices && commands_.pop(command); tell_released()) mixer_.apply(command);
    mixer_.render(out, frames);
    tell_released();
}

void Output::send(const Command& command, std::shared_ptr<const Clip> clip) {
    if (command.type == Command::Type::start) clips_[command.serial] = std::move(clip);
    if (!backlog_.empty() || !commands_.push(command)) backlog_.push_back(command);
}

void Output::collect() {
    std::uint64_t serial = 0;
    while (over_.pop(serial)) clips_.erase(serial);
    while (!backlog_.empty() && commands_.push(backlog_.front())) backlog_.pop_front();
}

}  // namespace aether::audio
