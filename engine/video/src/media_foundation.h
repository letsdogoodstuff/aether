#pragma once

// The functions of Windows that write videos. They are looked up when the first video is made: the N editions of Windows come without
// these libraries, and a program that names them in its imports would not start there at all.

#include <windows.h>

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>

#include "aether/core/error.h"

namespace aether::video {

struct MediaFoundation {
    decltype(&::MFStartup) startup = nullptr;
    decltype(&::MFShutdown) shutdown = nullptr;
    decltype(&::MFCreateAttributes) create_attributes = nullptr;
    decltype(&::MFCreateMediaType) create_type = nullptr;
    decltype(&::MFCreateSample) create_sample = nullptr;
    decltype(&::MFCreateMemoryBuffer) create_buffer = nullptr;
    decltype(&::MFCreateSinkWriterFromURL) create_writer = nullptr;
};
// The names are for the tests. Libraries that were found stay loaded.
Result<MediaFoundation> load_media_foundation(const wchar_t* platform = L"mfplat.dll", const wchar_t* read_write = L"mfreadwrite.dll");

}  // namespace aether::video
