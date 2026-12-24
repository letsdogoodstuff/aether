#pragma once

// H.264 video files. Development only.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>

#include "aether/core/error.h"

namespace aether::video {

// Not thread-safe. Dropping it before finish() leaves no file.
class VideoWriter {
public:
    struct Desc {
        std::filesystem::path path;  // .mp4; replaced only by finish()
        std::uint32_t width = 0, height = 0;  // even
        double fps = 60;                      // for the bit rate; pictures carry their own times
        bool realtime = false;                // the encoder keeps up rather than compressing best
        bool sound = false;                   // a track of 48 kHz stereo, AAC: see add_sound
    };
    static Result<std::unique_ptr<VideoWriter>> create(const Desc& desc);
    ~VideoWriter();
    VideoWriter(const VideoWriter&) = delete;
    VideoWriter& operator=(const VideoWriter&) = delete;

    // 8-bit sRGB in rows of `pitch` bytes. Times ascend. Waits while the encoder is behind.
    Result<void> add(std::span<const std::byte> rgba, std::uint32_t pitch, double seconds);
    // What comes next of the sound, from the video's beginning on: 16 bit, left and right in turn. Keep it within a
    // second of the pictures, or one waits for the other.
    Result<void> add_sound(std::span<const std::int16_t> stereo);
    Result<void> finish(double end_seconds);

    struct Impl;

private:
    explicit VideoWriter(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace aether::video
