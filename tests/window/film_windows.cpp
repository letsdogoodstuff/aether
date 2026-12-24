#include "window/film.h"

#include <windows.h>

#include <algorithm>
#include <cstring>

#include <combaseapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

namespace test {
namespace {
using Microsoft::WRL::ComPtr;

struct Session {
    CO_MTA_USAGE_COOKIE com = nullptr;
    Session() {
        (void)CoIncrementMTAUsage(&com);
        (void)MFStartup(MF_VERSION, MFSTARTUP_LITE);
    }
    Session(const Session&) = delete;
    Session& operator=(const Session&) = delete;
    ~Session() {
        (void)MFShutdown();
        if (com) CoDecrementMTAUsage(com);
    }
};
// Gives out one track, decoded by the system in software. Null without one.
ComPtr<IMFSourceReader> open(const std::filesystem::path& file, DWORD track, const GUID& major, const GUID& sub) {
    ComPtr<IMFSourceReader> reader;
    ComPtr<IMFMediaType> type;
    if (FAILED(MFCreateSourceReaderFromURL(file.c_str(), nullptr, &reader)) || FAILED(reader->SetStreamSelection(static_cast<DWORD>(MF_SOURCE_READER_ALL_STREAMS), FALSE)) ||
        FAILED(reader->SetStreamSelection(track, TRUE)) || FAILED(MFCreateMediaType(&type)) || FAILED(type->SetGUID(MF_MT_MAJOR_TYPE, major)) || FAILED(type->SetGUID(MF_MT_SUBTYPE, sub)) ||
        FAILED(reader->SetCurrentMediaType(track, nullptr, type.Get())))
        return nullptr;
    return reader;
}
// Calls `take` with the time and the bytes of each sample.
template <class Take>
void read(IMFSourceReader& reader, DWORD track, const Take& take) {
    for (;;) {
        DWORD flags = 0;
        LONGLONG time = 0;
        ComPtr<IMFSample> sample;
        if (FAILED(reader.ReadSample(track, 0, nullptr, &flags, &time, &sample)) || (flags & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_ERROR)) != 0) return;
        ComPtr<IMFMediaBuffer> buffer;
        BYTE* bytes = nullptr;
        DWORD size = 0;
        if (!sample || FAILED(sample->ConvertToContiguousBuffer(&buffer)) || FAILED(buffer->Lock(&bytes, nullptr, &size))) continue;
        take(static_cast<double>(time) / 1e7, bytes, std::size_t{size});
        (void)buffer->Unlock();
    }
}
}  // namespace

std::vector<Frame> decode(const std::filesystem::path& file) {
    std::vector<Frame> out;
    const Session session;
    constexpr DWORD kTrack = static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM);
    const ComPtr<IMFSourceReader> reader = open(file, kTrack, MFMediaType_Video, MFVideoFormat_NV12);
    if (!reader) return out;
    read(*reader.Get(), kTrack, [&](double time, const BYTE* bytes, std::size_t size) {
        // Asked for each time: the decoder knows it only once it has begun. Its rows are those of whole blocks of 16, of which `shown`
        // says what belongs to the picture.
        ComPtr<IMFMediaType> type;
        UINT32 w = 0, h = 0;
        MFVideoArea shown{};
        if (FAILED(reader->GetCurrentMediaType(kTrack, &type)) || FAILED(MFGetAttributeSize(type.Get(), MF_MT_FRAME_SIZE, &w, &h))) return;
        const std::size_t rows = size * 2 / 3 / w;
        if (SUCCEEDED(type->GetBlob(MF_MT_MINIMUM_DISPLAY_APERTURE, reinterpret_cast<UINT8*>(&shown), sizeof(shown), nullptr))) h = static_cast<UINT32>(shown.Area.cy);
        const std::size_t width = shown.Area.cx > 0 ? static_cast<std::size_t>(shown.Area.cx) : w;
        Frame f{.time = time};
        for (std::size_t y = h / 2 - 4; y < h / 2 + 4; ++y)
            for (std::size_t x = width / 2 - 4; x < width / 2 + 4; ++x) {
                // BT.709, 16 to 235, as the file says; tests/video looks whether it does.
                const BYTE* colors = bytes + (rows + y / 2) * w + x / 2 * 2;
                const float l = (static_cast<float>(bytes[y * w + x]) - 16) * 255 / 219, b = (static_cast<float>(colors[0]) - 128) * 255 / 224, r = (static_cast<float>(colors[1]) - 128) * 255 / 224;
                const std::array<float, 3> rgb{l + 1.5748f * r, l - 0.18732f * b - 0.46812f * r, l + 1.8556f * b};
                for (std::size_t c = 0; c < 3; ++c) f.center[c] += std::clamp(rgb[c], 0.0f, 255.0f) / 64;
            }
        out.push_back(f);
    });
    return out;
}

std::vector<float> decode_sound(const std::filesystem::path& file) {
    std::vector<float> out;
    const Session session;
    constexpr DWORD kTrack = static_cast<DWORD>(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
    const ComPtr<IMFSourceReader> reader = open(file, kTrack, MFMediaType_Audio, MFAudioFormat_Float);
    if (!reader) return out;
    read(*reader.Get(), kTrack, [&](double, const BYTE* bytes, std::size_t size) {
        std::vector<float> both(size / sizeof(float));
        std::memcpy(both.data(), bytes, both.size() * sizeof(float));
        for (std::size_t i = 0; i < both.size(); i += 2) out.push_back(both[i]);
    });
    return out;
}

}  // namespace test
