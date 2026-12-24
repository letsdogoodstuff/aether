#include <algorithm>
#include <cmath>
#include <format>

#include <miniaudio.h>

#include "aether/audio/mixer.h"

#define STB_VORBIS_HEADER_ONLY
#include "extras/stb_vorbis.c"

namespace aether::audio {
namespace {

constexpr std::uint64_t kMaxSeconds = 1800;  // half an hour, 345 MB of stereo at 48 kHz
constexpr std::uint32_t kMaxRate = 384'000;

std::unexpected<Errors> broken(const std::string& why) {
    return fail({.code = ErrorCode::invalid_value, .message = why, .hint = "wav, mp3, flac and ogg (Vorbis) can be read"});
}

Result<std::shared_ptr<const Clip>> load_ogg(const std::string& path) {
    int error = 0;
    const std::unique_ptr<stb_vorbis, void (*)(stb_vorbis*)> ogg(stb_vorbis_open_filename(path.c_str(), &error, nullptr), stb_vorbis_close);
    if (!ogg) return broken("the file cannot be decoded as ogg Vorbis");
    const stb_vorbis_info info = stb_vorbis_get_info(ogg.get());
    const auto frames = static_cast<std::uint64_t>(stb_vorbis_stream_length_in_samples(ogg.get()));
    if (info.channels < 1 || info.sample_rate == 0 || info.sample_rate > kMaxRate || frames == 0) return broken("the file holds no sound");
    if (frames / info.sample_rate >= kMaxSeconds) return broken("the clip is longer than 30 minutes");
    auto clip = std::make_shared<Clip>();
    clip->channels = static_cast<std::uint32_t>(std::min(info.channels, 2));
    clip->rate = info.sample_rate;
    clip->samples.resize(frames * clip->channels);
    std::size_t read = 0;
    while (read < frames) {
        const int got = stb_vorbis_get_samples_short_interleaved(ogg.get(), static_cast<int>(clip->channels), clip->samples.data() + read * clip->channels,
                                                                 static_cast<int>((frames - read) * clip->channels));
        if (got <= 0) break;
        read += static_cast<std::size_t>(got);
    }
    if (read == 0) return broken("the file holds no sound");
    clip->samples.resize(read * clip->channels);
    return clip;
}

Result<std::shared_ptr<const Clip>> decode(const std::filesystem::path& path) {
    std::error_code error;
    if (!std::filesystem::is_regular_file(path, error)) return fail(ErrorCode::not_found, "there is no such file");
    std::string extension = path.extension().string();
    std::ranges::transform(extension, extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (extension == ".ogg") return load_ogg(path.string());

    const std::string name = path.string();
    ma_decoder decoder;
    ma_decoder_config config = ma_decoder_config_init(ma_format_s16, 0, 0);
    if (ma_decoder_init_file(name.c_str(), &config, &decoder) != MA_SUCCESS) return broken("the file cannot be decoded");
    if (decoder.outputChannels > 2) {
        ma_decoder_uninit(&decoder);
        config.channels = 2;
        if (ma_decoder_init_file(name.c_str(), &config, &decoder) != MA_SUCCESS) return broken("the file cannot be decoded");
    }
    const std::unique_ptr<ma_decoder, ma_result (*)(ma_decoder*)> closed(&decoder, ma_decoder_uninit);
    auto clip = std::make_shared<Clip>();
    clip->channels = decoder.outputChannels;
    clip->rate = decoder.outputSampleRate;
    if (clip->rate == 0 || clip->rate > kMaxRate || clip->channels == 0) return broken("the file holds no sound");
    constexpr std::size_t kChunk = 65536;
    for (;;) {
        const std::size_t old = clip->samples.size();
        clip->samples.resize(old + kChunk * clip->channels);
        ma_uint64 got = 0;
        const ma_result result = ma_decoder_read_pcm_frames(&decoder, clip->samples.data() + old, kChunk, &got);
        clip->samples.resize(old + got * clip->channels);
        if (result != MA_SUCCESS || got == 0) break;
        if (clip->frames() / clip->rate >= kMaxSeconds) return broken("the clip is longer than 30 minutes");
    }
    if (clip->samples.empty()) return broken("the file holds no sound");
    clip->samples.shrink_to_fit();
    return clip;
}

}  // namespace

Result<std::shared_ptr<const Clip>> load_clip(const std::filesystem::path& path) {
    // A file's header may claim any length; nothing is thrown out of this module.
    try {
        return decode(path);
    } catch (const std::bad_alloc&) {
        return fail(ErrorCode::limit_exceeded, "there is not enough memory for the clip");
    }
}

std::uint64_t step_of(const Clip& clip, float pitch) {
    return static_cast<std::uint64_t>(std::llround(static_cast<double>(pitch) * clip.rate / kRate * 4294967296.0));
}

}  // namespace aether::audio
