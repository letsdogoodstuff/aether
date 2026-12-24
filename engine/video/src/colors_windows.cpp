#include <algorithm>
#include <array>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>

#include "colors_windows.h"

namespace aether::video {
namespace {
// 65536 times the matrix of BT.709 (0.2126, 0.7152, 0.0722), with 219 steps for brightness and 224 for colours out of 255. Each row of
// the colours adds up to 0, so that grey stays grey, and that of the brightness to 219 / 255.
constexpr int kY[3] = {11966, 40254, 4064}, kCb[3] = {-6596, -22188, 28784}, kCr[3] = {28784, -26145, -2639};
}  // namespace

void to_nv12(const std::byte* rgba, std::size_t pitch, std::uint32_t width, std::uint32_t height, std::uint8_t* luma, std::uint8_t* chroma) {
    for (std::size_t y = 0; y < height; ++y) {
        const auto* p = reinterpret_cast<const std::uint8_t*>(rgba + y * pitch);
        std::uint8_t* const to = luma + y * width;
        for (std::size_t x = 0; x < width; ++x)
            to[x] = static_cast<std::uint8_t>((kY[0] * p[x * 4] + kY[1] * p[x * 4 + 1] + kY[2] * p[x * 4 + 2] + (16 << 16) + (1 << 15)) >> 16);
    }
    for (std::size_t y = 0; y < height; y += 2) {
        const auto* a = reinterpret_cast<const std::uint8_t*>(rgba + y * pitch);
        const std::uint8_t* const b = a + pitch;
        std::uint8_t* const to = chroma + y / 2 * width;
        const auto store = [&](std::size_t x, std::size_t before) {
            int c[3];  // eight times the colour there: 1, 2, 1 across, and both rows
            for (std::size_t i = 0; i < 3; ++i)
                c[i] = a[before * 4 + i] + 2 * a[x * 4 + i] + a[x * 4 + 4 + i] + b[before * 4 + i] + 2 * b[x * 4 + i] + b[x * 4 + 4 + i];
            const auto one = [&](const int (&k)[3]) { return static_cast<std::uint8_t>(std::min((k[0] * c[0] + k[1] * c[1] + k[2] * c[2] + (128 << 19) + (1 << 18)) >> 19, 255)); };
            to[x] = one(kCb);
            to[x + 1] = one(kCr);
        };
        store(0, 0);
        for (std::size_t x = 2; x < width; x += 2) store(x, x - 1);
    }
}

namespace {
// One box of the file: four bytes of size with itself, four of its kind, and what is in it. ISO/IEC 14496-12.
struct Box { std::size_t begin = 0, body = 0, end = 0; };

std::uint32_t number(std::string_view bytes, std::size_t at) {
    std::uint32_t v = 0;
    for (std::size_t i = 0; i < 4; ++i) v = v << 8 | static_cast<std::uint8_t>(bytes[at + i]);
    return v;
}
std::string bytes_of(std::uint32_t v) { return {static_cast<char>(v >> 24), static_cast<char>(v >> 16 & 0xff), static_cast<char>(v >> 8 & 0xff), static_cast<char>(v & 0xff)}; }
std::optional<Box> find(std::string_view bytes, std::size_t from, std::size_t end, std::string_view kind) {
    while (from + 8 <= end) {
        const std::size_t size = number(bytes, from);
        if (size < 8 || size > end - from) return std::nullopt;
        if (bytes.substr(from + 4, 4) == kind) return Box{from, from + 8, from + size};
        from += size;
    }
    return std::nullopt;
}
// Puts the box of the colours behind what is in the entry of the video track, unless it has one. False if the file is not as expected.
bool insert_colors(std::string& moov) {
    const std::string colors = bytes_of(19) + "colrnclx" + std::string("\0\1\0\15\0\1\0", 7);  // ITU-T H.273: primaries of BT.709, sRGB, matrix of BT.709, not the full range
    const auto top = find(moov, 0, moov.size(), "moov");
    if (!top) return false;
    for (std::size_t from = top->body; const auto track = find(moov, from, top->end, "trak"); from = track->end) {
        std::array<Box, 7> way{*top, *track};
        std::size_t depth = 2;
        for (const std::string_view kind : {"mdia", "minf", "stbl", "stsd", "avc1"}) {
            // The list of formats begins with a version and its length.
            const Box& in = way[depth - 1];
            const auto next = find(moov, in.body + (kind == "avc1" ? 8 : 0), in.end, kind);
            if (!next) break;
            way[depth++] = *next;
        }
        if (depth < way.size()) continue;  // the sound
        // The entry begins with 78 bytes of its own, the size of the pictures for example.
        if (find(moov, way.back().body + 78, way.back().end, "colr")) return true;
        for (const Box& b : way) moov.replace(b.begin, 4, bytes_of(static_cast<std::uint32_t>(b.end - b.begin + colors.size())));
        moov.insert(way.back().end, colors);
        return true;
    }
    return false;
}
}  // namespace

Result<void> say_colors(const std::filesystem::path& path) {
    const auto failed = [&](std::string_view why) { return fail(ErrorCode::internal, "finishing the video failed: " + std::string(why)); };
    std::fstream file(path, std::ios::in | std::ios::out | std::ios::binary);
    std::error_code error;
    const std::uint64_t size = std::filesystem::file_size(path, error);
    if (!file || error) return failed("its file cannot be opened again");
    // What describes the tracks comes last, so it can grow without anything else moving.
    for (std::uint64_t at = 0; at + 8 <= size;) {
        std::string head(16, '\0');
        file.seekg(static_cast<std::streamoff>(at));
        file.read(head.data(), static_cast<std::streamsize>(std::min<std::uint64_t>(16, size - at)));
        if (!file) return failed("its file cannot be read again");
        std::uint64_t length = number(head, 0);
        if (length == 1) length = std::uint64_t{number(head, 8)} << 32 | number(head, 12);  // pictures of more than 4 GB
        if (length < 8 || length > size - at) break;
        if (std::string_view(head).substr(4, 4) == "moov") {
            if (at + length != size) break;
            std::string moov(static_cast<std::size_t>(length), '\0');
            file.seekg(static_cast<std::streamoff>(at));
            file.read(moov.data(), static_cast<std::streamsize>(moov.size()));
            if (!file) return failed("its file cannot be read again");
            if (!insert_colors(moov)) break;
            // Makes room first: without it the file is still what it was.
            std::filesystem::resize_file(path, at + moov.size(), error);
            if (error) return failed("its colours cannot be written: " + error.message());
            file.seekp(static_cast<std::streamoff>(at));
            file.write(moov.data(), static_cast<std::streamsize>(moov.size()));
            file.close();
            if (!file) return failed("its colours cannot be written");
            return {};
        }
        at += length;
    }
    return failed("Windows wrote a file that is not laid out as expected");
}

}  // namespace aether::video
