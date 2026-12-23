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
    };
    static Result<std::unique_ptr<VideoWriter>> create(const Desc& desc);
    ~VideoWriter();
    VideoWriter(const VideoWriter&) = delete;
    VideoWriter& operator=(const VideoWriter&) = delete;

    // 8-bit sRGB in rows of `pitch` bytes. Times ascend. Waits while the encoder is behind.
    Result<void> add(std::span<const std::byte> rgba, std::uint32_t pitch, double seconds);
    Result<void> finish(double end_seconds);

    struct Impl;

private:
    explicit VideoWriter(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace aether::video
