#include "window/film.h"

#import <AVFoundation/AVFoundation.h>

namespace test {

std::vector<Frame> decode(const std::filesystem::path& file) {
    std::vector<Frame> out;
    @autoreleasepool {
        AVURLAsset* const asset = [AVURLAsset assetWithURL:[NSURL fileURLWithPath:@(file.c_str())]];
        AVAssetReader* const reader = [AVAssetReader assetReaderWithAsset:asset error:nil];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        AVAssetTrack* const track = [asset tracksWithMediaType:AVMediaTypeVideo].firstObject;
#pragma clang diagnostic pop
        if (!reader || !track) return out;
        AVAssetReaderTrackOutput* const output = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:track
            outputSettings:@{(__bridge NSString*)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA)}];
        [reader addOutput:output];
        [reader startReading];
        while (CMSampleBufferRef sample = [output copyNextSampleBuffer]) {
            if (const CVImageBufferRef image = CMSampleBufferGetImageBuffer(sample)) {
                CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
                const auto* const bytes = static_cast<const std::uint8_t*>(CVPixelBufferGetBaseAddress(image));
                const std::size_t pitch = CVPixelBufferGetBytesPerRow(image), w = CVPixelBufferGetWidth(image), h = CVPixelBufferGetHeight(image);
                Frame f{.time = CMTimeGetSeconds(CMSampleBufferGetPresentationTimeStamp(sample))};
                for (std::size_t y = h / 2 - 4; y < h / 2 + 4; ++y)
                    for (std::size_t x = w / 2 - 4; x < w / 2 + 4; ++x)
                        for (std::size_t c = 0; c < 3; ++c) f.center[c] += static_cast<float>(bytes[y * pitch + x * 4 + 2 - c]) / 64;
                CVPixelBufferUnlockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
                out.push_back(f);
            }
            CFRelease(sample);
        }
    }
    return out;
}

std::vector<float> decode_sound(const std::filesystem::path& file) {
    std::vector<float> out;
    @autoreleasepool {
        AVURLAsset* const asset = [AVURLAsset assetWithURL:[NSURL fileURLWithPath:@(file.c_str())]];
        AVAssetReader* const reader = [AVAssetReader assetReaderWithAsset:asset error:nil];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        AVAssetTrack* const track = [asset tracksWithMediaType:AVMediaTypeAudio].firstObject;
#pragma clang diagnostic pop
        if (!reader || !track) return out;
        AVAssetReaderTrackOutput* const output = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:track outputSettings:@{
            AVFormatIDKey : @(kAudioFormatLinearPCM), AVSampleRateKey : @48000, AVNumberOfChannelsKey : @2, AVLinearPCMBitDepthKey : @32,
            AVLinearPCMIsFloatKey : @YES, AVLinearPCMIsNonInterleaved : @NO, AVLinearPCMIsBigEndianKey : @NO}];
        [reader addOutput:output];
        [reader startReading];
        while (CMSampleBufferRef sample = [output copyNextSampleBuffer]) {
            if (const CMBlockBufferRef block = CMSampleBufferGetDataBuffer(sample)) {
                std::vector<float> both(CMBlockBufferGetDataLength(block) / sizeof(float));
                CMBlockBufferCopyDataBytes(block, 0, both.size() * sizeof(float), both.data());
                for (std::size_t i = 0; i < both.size(); i += 2) out.push_back(both[i]);
            }
            CFRelease(sample);
        }
    }
    return out;
}

}  // namespace test
