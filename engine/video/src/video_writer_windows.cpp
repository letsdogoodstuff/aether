#include "aether/video/video_writer.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <optional>
#include <string>
#include <system_error>

#include "colors_windows.h"
#include "media_foundation.h"

#include <codecapi.h>
#include <combaseapi.h>
#include <mferror.h>
#include <wrl/client.h>

namespace aether::video {
namespace {
using Microsoft::WRL::ComPtr;

constexpr std::int64_t kSecond = 10'000'000;  // Windows counts in units of 100 ns
constexpr int kSoundRate = 48'000;

std::unexpected<Errors> failed(const std::string& what, HRESULT code) {
    if (code == E_OUTOFMEMORY) return fail(ErrorCode::limit_exceeded, what + ": there is not enough memory");
    if (code == HRESULT_FROM_WIN32(ERROR_DISK_FULL) || code == HRESULT_FROM_WIN32(ERROR_HANDLE_DISK_FULL)) return fail(ErrorCode::limit_exceeded, what + ": the disk is full");
    if (HRESULT_FACILITY(code) == FACILITY_WIN32) return fail(ErrorCode::internal, what + ": " + std::system_category().message(HRESULT_CODE(code)));
    return fail(ErrorCode::internal, std::format("{}: error {:#010x} of Windows", what, static_cast<std::uint32_t>(code)));
}
std::unexpected<Errors> over() { return fail(ErrorCode::internal, "the video was finished before"); }
Error no_encoder(std::string what) {
    return {.code = ErrorCode::capability_missing, .message = "this Windows cannot write videos: " + std::move(what),
            .hint = "the N editions of Windows need the Media Feature Pack, under Settings, Optional features; or take pictures with capture instead"};
}
// Empty if it worked. What scans a new file, or shows the old one's first picture, holds it for an instant; a player holds it for long.
std::string rename_over(const std::filesystem::path& from, const std::filesystem::path& to) {
    for (int tries = 0;; ++tries) {
        if (::MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING)) return {};
        const DWORD code = ::GetLastError();
        if ((code != ERROR_SHARING_VIOLATION && code != ERROR_ACCESS_DENIED && code != ERROR_LOCK_VIOLATION) || tries == 40) return std::system_category().message(static_cast<int>(code));
        ::Sleep(5);
    }
}
// What the system has to say for a while, whichever thread the writer is used on: none of ours has to set up COM for it.
struct Session {
    MediaFoundation api;
    CO_MTA_USAGE_COOKIE com = nullptr;
    bool started = false;
    Session() = default;
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    ~Session() {
        if (started) api.shutdown();
        if (com) CoDecrementMTAUsage(com);
    }
};
}  // namespace

Result<MediaFoundation> load_media_foundation(const wchar_t* platform, const wchar_t* read_write) {
    MediaFoundation m;
    const HMODULE a = LoadLibraryExW(platform, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32), b = LoadLibraryExW(read_write, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    const auto find = [](HMODULE from, const char* name, auto& to) {
        to = from ? reinterpret_cast<std::remove_reference_t<decltype(to)>>(reinterpret_cast<void*>(GetProcAddress(from, name))) : nullptr;
        return to != nullptr;
    };
    if (!find(a, "MFStartup", m.startup) || !find(a, "MFShutdown", m.shutdown) || !find(a, "MFCreateAttributes", m.create_attributes) || !find(a, "MFCreateMediaType", m.create_type) ||
        !find(a, "MFCreateSample", m.create_sample) || !find(a, "MFCreateMemoryBuffer", m.create_buffer) || !find(b, "MFCreateSinkWriterFromURL", m.create_writer))
        return fail(no_encoder("Media Foundation is not installed"));
    return m;
}

struct VideoWriter::Impl {
    Desc desc;
    std::filesystem::path partial;
    Session session;  // ends after everything below is gone
    ComPtr<IMFSinkWriter> writer;
    DWORD pictures = 0, sound = 0;  // the numbers of the tracks
    // The latest picture waits here for the next one, or for the end: only that tells for how long it is seen.
    ComPtr<IMFSample> waiting;
    // The file counts in thousandths of a picture: Windows makes 1000 times the rate its timescale, whatever it is given. So pictures at
    // that rate are exact, and all others as good as that.
    std::int64_t scale = 60'000;
    std::int64_t last = -1;  // the time of `waiting`, in these
    std::int64_t ticks(double seconds) const { return static_cast<std::int64_t>(std::llround(seconds * static_cast<double>(scale))); }
    // Up or down makes no difference to the file: Windows finds the nearest of its steps.
    std::int64_t of_windows(std::int64_t ticks) const { return (ticks * kSecond + scale - 1) / scale; }
    std::int64_t sounded = 0;  // stereo samples written
    bool whole = false;  // the file is complete and stays, even if it cannot have its name

    Result<void> write_waiting(std::int64_t until) {
        if (!waiting) return {};
        HRESULT hr = waiting->SetSampleDuration(of_windows(until) - of_windows(last));
        if (SUCCEEDED(hr)) hr = writer->WriteSample(pictures, waiting.Get());  // waits while the encoder is behind
        waiting.Reset();
        if (FAILED(hr)) return failed("writing the video failed", hr);
        return {};
    }
    // A sample with room for so many bytes, filled by `fill`.
    template <class Fill>
    Result<ComPtr<IMFSample>> sample(std::size_t size, std::int64_t time, const Fill& fill) {
        ComPtr<IMFMediaBuffer> buffer;
        ComPtr<IMFSample> out;
        BYTE* to = nullptr;
        HRESULT hr = session.api.create_buffer(static_cast<DWORD>(size), &buffer);
        if (SUCCEEDED(hr)) hr = buffer->Lock(&to, nullptr, nullptr);
        if (SUCCEEDED(hr)) {
            fill(to);
            hr = buffer->Unlock();
        }
        if (SUCCEEDED(hr)) hr = buffer->SetCurrentLength(static_cast<DWORD>(size));
        if (SUCCEEDED(hr)) hr = session.api.create_sample(&out);
        if (SUCCEEDED(hr)) hr = out->AddBuffer(buffer.Get());
        if (SUCCEEDED(hr)) hr = out->SetSampleTime(time);
        if (FAILED(hr)) return failed("there is no room for a part of the video", hr);
        return out;
    }
    HRESULT add_pictures() {
        const double bits = 0.2 * desc.width * desc.height * desc.fps;
        ComPtr<IMFMediaType> file, ours;
        HRESULT hr = S_OK;
        for (const bool of_file : {true, false}) {
            ComPtr<IMFMediaType>& made = of_file ? file : ours;
            if (FAILED(hr = session.api.create_type(&made))) return hr;
            IMFMediaType& type = *made.Get();
            for (const HRESULT set : {type.SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video), type.SetGUID(MF_MT_SUBTYPE, of_file ? MFVideoFormat_H264 : MFVideoFormat_NV12),
                                      MFSetAttributeSize(&type, MF_MT_FRAME_SIZE, desc.width, desc.height), MFSetAttributeRatio(&type, MF_MT_FRAME_RATE, static_cast<UINT32>(scale), 1000),
                                      MFSetAttributeRatio(&type, MF_MT_PIXEL_ASPECT_RATIO, 1, 1), type.SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive),
                                      // Pictures are sRGB, and the file says so.
                                      type.SetUINT32(MF_MT_VIDEO_PRIMARIES, MFVideoPrimaries_BT709), type.SetUINT32(MF_MT_TRANSFER_FUNCTION, MFVideoTransFunc_sRGB),
                                      type.SetUINT32(MF_MT_YUV_MATRIX, MFVideoTransferMatrix_BT709), type.SetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, MFNominalRange_16_235)})
                if (FAILED(set)) return set;
        }
        if (FAILED(hr = file->SetUINT32(MF_MT_AVG_BITRATE, static_cast<UINT32>(std::clamp(bits, 64e3, 240e6))))) return hr;
        if (FAILED(hr = file->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High))) return hr;
        if (FAILED(hr = ours->SetUINT32(MF_MT_DEFAULT_STRIDE, desc.width))) return hr;
        if (FAILED(hr = writer->AddStream(file.Get(), &pictures))) return hr;
        // Pictures leave in the order in which they came. Otherwise each would be shown as late as the first has to wait for the second,
        // as this file format of Windows does not say that its beginning is to be left out.
        ComPtr<IMFAttributes> how;
        if (FAILED(hr = session.api.create_attributes(&how, 2))) return hr;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wlanguage-extension-token"  // __uuidof, in the names of the header
        if (FAILED(hr = how->SetUINT32(CODECAPI_AVEncMPVDefaultBPictureCount, 0))) return hr;
#pragma clang diagnostic pop
        // `realtime` changes nothing: this encoder takes its fastest way by itself. How many threads it uses is left to it as well: with
        // fewer it needs less memory, but falls behind as soon as others are busy (docs/architecture/window.md).
        return writer->SetInputMediaType(pictures, ours.Get(), how.Get());
    }
    HRESULT add_track_of_sound() {
        ComPtr<IMFMediaType> file, ours;
        HRESULT hr = S_OK;
        for (const bool aac : {true, false}) {
            ComPtr<IMFMediaType>& made = aac ? file : ours;
            if (FAILED(hr = session.api.create_type(&made))) return hr;
            IMFMediaType& type = *made.Get();
            for (const HRESULT set : {type.SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio), type.SetGUID(MF_MT_SUBTYPE, aac ? MFAudioFormat_AAC : MFAudioFormat_PCM),
                                      type.SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kSoundRate), type.SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2), type.SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16),
                                      type.SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, aac ? 24'000 : kSoundRate * 4)})  // 192 kbit/s, the most that this encoder has
                if (FAILED(set)) return set;
            if (!aac && FAILED(hr = type.SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4))) return hr;
        }
        if (FAILED(hr = writer->AddStream(file.Get(), &sound))) return hr;
        return writer->SetInputMediaType(sound, ours.Get(), nullptr);
    }
};

VideoWriter::VideoWriter(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

VideoWriter::~VideoWriter() {
    if (impl_->whole) return;
    impl_->waiting.Reset();
    impl_->writer.Reset();  // closes the file
    std::error_code ignored;
    std::filesystem::remove(impl_->partial, ignored);
}

Result<std::unique_ptr<VideoWriter>> VideoWriter::create(const Desc& desc) {
    if (desc.width == 0 || desc.height == 0 || desc.width % 2 != 0 || desc.height % 2 != 0)
        return fail(ErrorCode::invalid_value, "a video's width and height must be even", "width");
    auto api = load_media_foundation();
    if (!api) return fail(std::move(api.error()));
    // From here on its destructor tidies up.
    std::unique_ptr<VideoWriter> out(new VideoWriter(std::make_unique<Impl>()));
    Impl& w = *out->impl_;
    w.desc = desc;
    w.scale = std::clamp(std::llround(desc.fps * 1000), 1000LL, 172'000LL);  // H.264 has no more pictures a second, though a video may
    w.partial = desc.path;
    w.partial += ".partial.mp4";
    w.session.api = *api;
    std::error_code ignored;
    std::filesystem::remove(w.partial, ignored);
    HRESULT hr = CoIncrementMTAUsage(&w.session.com);
    if (SUCCEEDED(hr)) hr = api->startup(MF_VERSION, MFSTARTUP_LITE);
    if (FAILED(hr)) return failed("Media Foundation does not start", hr);
    w.session.started = true;
    // Encoders of graphics cards are only used if asked for, so this is the system's own, which every machine has.
    if (FAILED(hr = api->create_writer(w.partial.c_str(), nullptr, nullptr, &w.writer))) return failed("cannot create the video " + desc.path.string(), hr);
    if (FAILED(hr = w.add_pictures())) {
        if (hr == MF_E_TOPO_CODEC_NOT_FOUND) return fail(no_encoder("there is no encoder for H.264"));
        if (hr == E_OUTOFMEMORY) return failed("cannot set up the video", hr);
        return fail({.code = ErrorCode::capability_missing, .message = std::format("the encoder of Windows does not take a video of {}x{} (error {:#010x})", desc.width, desc.height, static_cast<std::uint32_t>(hr)), .path = "width"});
    }
    if (desc.sound && FAILED(hr = w.add_track_of_sound())) {
        if (hr == MF_E_TOPO_CODEC_NOT_FOUND) return fail(no_encoder("there is no encoder for AAC"));
        return failed("cannot set up the video's sound", hr);
    }
    if (FAILED(hr = w.writer->BeginWriting())) return failed("cannot write the video", hr);
    return out;
}

Result<void> VideoWriter::add(std::span<const std::byte> rgba, std::uint32_t pitch, double seconds) {
    Impl& w = *impl_;
    if (!w.writer) return over();
    if (rgba.size() < std::size_t{pitch} * (w.desc.height - 1) + std::size_t{w.desc.width} * 4) return fail(ErrorCode::internal, "the picture is smaller than the video");
    const std::int64_t time = std::max(w.last + 1, w.ticks(seconds));
    if (auto ok = w.write_waiting(time); !ok) return ok;
    const std::size_t pixels = std::size_t{w.desc.width} * w.desc.height;
    auto next = w.sample(pixels / 2 * 3, w.of_windows(time), [&](BYTE* to) { to_nv12(rgba.data(), pitch, w.desc.width, w.desc.height, to, to + pixels); });
    if (!next) return fail(std::move(next.error()));
    w.waiting = std::move(*next);
    w.last = time;
    return {};
}

Result<void> VideoWriter::add_sound(std::span<const std::int16_t> stereo) {
    Impl& w = *impl_;
    if (!w.writer) return over();
    if (!w.desc.sound) return fail(ErrorCode::internal, "the video was made without sound");
    const auto frames = static_cast<std::int64_t>(stereo.size() / 2);
    if (frames == 0) return {};
    const auto time = [](std::int64_t sample) { return sample * kSecond / kSoundRate; };
    const std::size_t bytes = static_cast<std::size_t>(frames) * 4;
    auto next = w.sample(bytes, time(w.sounded), [&](BYTE* to) { std::memcpy(to, stereo.data(), bytes); });
    if (!next) return fail(std::move(next.error()));
    HRESULT hr = (*next)->SetSampleDuration(time(w.sounded + frames) - time(w.sounded));
    if (SUCCEEDED(hr)) hr = w.writer->WriteSample(w.sound, next->Get());
    if (FAILED(hr)) return failed("writing the video's sound failed", hr);
    w.sounded += frames;
    return {};
}

Result<void> VideoWriter::finish(double end_seconds) {
    Impl& w = *impl_;
    if (!w.writer) return over();
    if (w.last < 0) return fail(ErrorCode::internal, "finishing the video failed: it has no pictures");
    if (auto ok = w.write_waiting(std::max(w.last + 1, w.ticks(end_seconds))); !ok) return ok;
    if (const HRESULT hr = w.writer->Finalize(); FAILED(hr)) return failed("finishing the video failed", hr);
    w.writer.Reset();  // closes the file, which cannot be changed or renamed before
    w.whole = true;
    const auto kept = [&](ErrorCode code, const std::string& why, std::string hint) {
        return fail({.code = code, .message = std::format("{}. The video is whole and kept as {}", why, w.partial.filename().string()), .hint = std::move(hint)});
    };
    if (auto ok = say_colors(w.partial); !ok) return kept(ok.error()[0].code, ok.error()[0].message, "It does not say which colours it has, so players guess; rename it, as the next video of this name removes it");
    if (const std::string why = rename_over(w.partial, w.desc.path); !why.empty())
        return kept(ErrorCode::permission_denied, "cannot write " + w.desc.path.string() + ": " + why, "Close what has the older video open, a player for example, then rename this one: the next video of this name removes it");
    return {};
}

}  // namespace aether::video
