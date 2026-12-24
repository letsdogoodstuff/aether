#include "aether/video/video_writer.h"

#import <AVFoundation/AVFoundation.h>

#include <cstring>
#include <string>
#include <thread>

namespace aether::video {
namespace {
constexpr int kTimescale = 90'000;
constexpr int kSoundRate = 48'000;

std::string text(NSError* error) { return error ? std::string(error.localizedDescription.UTF8String) : std::string("unknown reason"); }
std::unexpected<Errors> failed(const std::string& what, NSError* error) { return fail(ErrorCode::internal, what + ": " + text(error)); }
}  // namespace

struct VideoWriter::Impl {
    Desc desc;
    std::filesystem::path partial;
    AVAssetWriter* writer = nil;
    AVAssetWriterInput* input = nil;
    AVAssetWriterInputPixelBufferAdaptor* adaptor = nil;
    AVAssetWriterInput* sound = nil;
    CMAudioFormatDescriptionRef format = nullptr;
    std::int64_t sounded = 0;  // stereo samples written
    ~Impl() {
        if (format) CFRelease(format);
    }
    std::int64_t last = -1;
    bool finished = false;
};

VideoWriter::VideoWriter(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

VideoWriter::~VideoWriter() {
    if (impl_->finished) return;
    @autoreleasepool {
        if (impl_->writer.status == AVAssetWriterStatusWriting) [impl_->writer cancelWriting];
    }
    std::error_code ignored;
    std::filesystem::remove(impl_->partial, ignored);
}

Result<std::unique_ptr<VideoWriter>> VideoWriter::create(const Desc& desc) {
    if (desc.width == 0 || desc.height == 0 || desc.width % 2 != 0 || desc.height % 2 != 0)
        return fail(ErrorCode::invalid_value, "a video's width and height must be even", "width");
    @autoreleasepool {
        auto impl = std::make_unique<Impl>();
        impl->desc = desc;
        impl->partial = desc.path;
        impl->partial += ".partial.mp4";
        std::error_code ignored;
        std::filesystem::remove(impl->partial, ignored);
        NSError* error = nil;
        NSURL* url = [NSURL fileURLWithPath:@(impl->partial.c_str())];
        impl->writer = [AVAssetWriter assetWriterWithURL:url fileType:AVFileTypeMPEG4 error:&error];
        if (!impl->writer) return failed("cannot create the video", error);
        const double bits = 0.2 * desc.width * desc.height * desc.fps;
        NSDictionary* settings = @{
            AVVideoCodecKey : AVVideoCodecTypeH264,
            AVVideoWidthKey : @(desc.width),
            AVVideoHeightKey : @(desc.height),
            // Pictures are sRGB, and the file says so.
            AVVideoColorPropertiesKey : @{
                AVVideoColorPrimariesKey : AVVideoColorPrimaries_ITU_R_709_2,
                AVVideoTransferFunctionKey : AVVideoTransferFunction_IEC_sRGB,
                AVVideoYCbCrMatrixKey : AVVideoYCbCrMatrix_ITU_R_709_2,
            },
            AVVideoCompressionPropertiesKey : @{
                AVVideoAverageBitRateKey : @(bits),
                AVVideoProfileLevelKey : AVVideoProfileLevelH264HighAutoLevel,
                AVVideoExpectedSourceFrameRateKey : @(desc.fps),
            },
        };
        if (![impl->writer canApplyOutputSettings:settings forMediaType:AVMediaTypeVideo])
            return fail(ErrorCode::capability_missing, "this Mac cannot encode a video of this size", "width");
        impl->input = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo outputSettings:settings];
        impl->input.expectsMediaDataInRealTime = desc.realtime;
        impl->input.mediaTimeScale = kTimescale;
        impl->adaptor = [AVAssetWriterInputPixelBufferAdaptor
            assetWriterInputPixelBufferAdaptorWithAssetWriterInput:impl->input
                                       sourcePixelBufferAttributes:@{
                                           (__bridge NSString*)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA),
                                           (__bridge NSString*)kCVPixelBufferWidthKey : @(desc.width),
                                           (__bridge NSString*)kCVPixelBufferHeightKey : @(desc.height),
                                           (__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey : @{},
                                       }];
        [impl->writer addInput:impl->input];
        if (desc.sound) {
            AudioStreamBasicDescription pcm{};
            pcm.mSampleRate = kSoundRate;
            pcm.mFormatID = kAudioFormatLinearPCM;
            pcm.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
            pcm.mBytesPerPacket = pcm.mBytesPerFrame = 4;
            pcm.mFramesPerPacket = 1;
            pcm.mChannelsPerFrame = 2;
            pcm.mBitsPerChannel = 16;
            if (CMAudioFormatDescriptionCreate(nullptr, &pcm, 0, nullptr, 0, nullptr, nullptr, &impl->format) != noErr) return fail(ErrorCode::internal, "cannot describe the video's sound");
            NSDictionary* aac = @{AVFormatIDKey : @(kAudioFormatMPEG4AAC), AVSampleRateKey : @(kSoundRate), AVNumberOfChannelsKey : @2, AVEncoderBitRateKey : @192000};
            impl->sound = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeAudio outputSettings:aac];
            impl->sound.expectsMediaDataInRealTime = desc.realtime;
            [impl->writer addInput:impl->sound];
        }
        if (![impl->writer startWriting]) return failed("cannot write the video", impl->writer.error);
        [impl->writer startSessionAtSourceTime:kCMTimeZero];
        return std::unique_ptr<VideoWriter>(new VideoWriter(std::move(impl)));
    }
}

Result<void> VideoWriter::add(std::span<const std::byte> rgba, std::uint32_t pitch, double seconds) {
    Impl& w = *impl_;
    if (rgba.size() < std::size_t{pitch} * (w.desc.height - 1) + std::size_t{w.desc.width} * 4) return fail(ErrorCode::internal, "the picture is smaller than the video");
    @autoreleasepool {
        while (!w.input.readyForMoreMediaData && w.writer.status == AVAssetWriterStatusWriting) std::this_thread::sleep_for(std::chrono::microseconds(200));
        if (w.writer.status != AVAssetWriterStatusWriting) return failed("writing the video failed", w.writer.error);
        CVPixelBufferRef buffer = nullptr;
        if (CVPixelBufferPoolCreatePixelBuffer(nullptr, w.adaptor.pixelBufferPool, &buffer) != kCVReturnSuccess || !buffer)
            return fail(ErrorCode::internal, "there is no memory for a video picture");
        CVPixelBufferLockBaseAddress(buffer, 0);
        auto* to = static_cast<std::uint8_t*>(CVPixelBufferGetBaseAddress(buffer));
        const std::size_t to_pitch = CVPixelBufferGetBytesPerRow(buffer);
        for (std::size_t y = 0; y < w.desc.height; ++y) {
            const std::byte* from = rgba.data() + y * pitch;
            std::uint8_t* row = to + y * to_pitch;
            for (std::size_t x = 0; x < w.desc.width; ++x) {
                std::uint32_t p = 0;
                std::memcpy(&p, from + x * 4, 4);
                p = (p & 0xff00ff00u) | (p & 0xffu) << 16 | (p >> 16 & 0xffu);
                std::memcpy(row + x * 4, &p, 4);
            }
        }
        CVPixelBufferUnlockBaseAddress(buffer, 0);
        w.last = std::max(w.last + 1, static_cast<std::int64_t>(seconds * kTimescale + 0.5));
        const BOOL ok = [w.adaptor appendPixelBuffer:buffer withPresentationTime:CMTimeMake(w.last, kTimescale)];
        CVPixelBufferRelease(buffer);
        if (!ok) return failed("writing the video failed", w.writer.error);
    }
    return {};
}

Result<void> VideoWriter::add_sound(std::span<const std::int16_t> stereo) {
    Impl& w = *impl_;
    if (!w.sound) return fail(ErrorCode::internal, "the video was made without sound");
    const auto frames = static_cast<CMItemCount>(stereo.size() / 2);
    if (frames == 0) return {};
    @autoreleasepool {
        while (!w.sound.readyForMoreMediaData && w.writer.status == AVAssetWriterStatusWriting) std::this_thread::sleep_for(std::chrono::microseconds(200));
        if (w.writer.status != AVAssetWriterStatusWriting) return failed("writing the video failed", w.writer.error);
        const std::size_t bytes = static_cast<std::size_t>(frames) * 4;
        CMBlockBufferRef block = nullptr;
        if (CMBlockBufferCreateWithMemoryBlock(nullptr, nullptr, bytes, nullptr, nullptr, 0, bytes, kCMBlockBufferAssureMemoryNowFlag, &block) != noErr)
            return fail(ErrorCode::internal, "there is no memory for the video's sound");
        CMSampleBufferRef buffer = nullptr;
        OSStatus status = CMBlockBufferReplaceDataBytes(stereo.data(), block, 0, bytes);
        if (status == noErr)
            status = CMAudioSampleBufferCreateReadyWithPacketDescriptions(nullptr, block, w.format, frames, CMTimeMake(w.sounded, kSoundRate), nullptr, &buffer);
        const BOOL ok = status == noErr && [w.sound appendSampleBuffer:buffer];
        if (buffer) CFRelease(buffer);
        CFRelease(block);
        if (!ok) return failed("writing the video's sound failed", w.writer.error);
        w.sounded += frames;
    }
    return {};
}

Result<void> VideoWriter::finish(double end_seconds) {
    Impl& w = *impl_;
    @autoreleasepool {
        [w.input markAsFinished];
        [w.sound markAsFinished];
        [w.writer endSessionAtSourceTime:CMTimeMake(std::max(w.last + 1, static_cast<std::int64_t>(end_seconds * kTimescale + 0.5)), kTimescale)];
        dispatch_semaphore_t done = dispatch_semaphore_create(0);
        [w.writer finishWritingWithCompletionHandler:^{ dispatch_semaphore_signal(done); }];
        dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
        if (w.writer.status != AVAssetWriterStatusCompleted) return failed("finishing the video failed", w.writer.error);
    }
    std::error_code error;
    std::filesystem::rename(w.partial, w.desc.path, error);
    if (error) return fail(ErrorCode::permission_denied, "cannot write " + w.desc.path.string() + ": " + error.message());
    w.finished = true;
    return {};
}

}  // namespace aether::video
