#pragma once

// Memory shared between PixelCapture, which writes the pictures, and the camera component inside
// browsers and other programs, which reads them. 32-bit and 64-bit readers see the same layout.

#include <atomic>
#include <cstdint>
#include <cstring>
#include <guiddef.h>

namespace pc::camera {

// {6E2B0B53-3C0E-4B0E-9F0B-5C7A3D1E8A41}
inline constexpr GUID kClassId = {0x6e2b0b53, 0x3c0e, 0x4b0e, {0x9f, 0x0b, 0x5c, 0x7a, 0x3d, 0x1e, 0x8a, 0x41}};
inline constexpr wchar_t kDeviceName[] = L"PixelCapture Virtual Camera";

// Increase the number whenever the layout below changes.
inline constexpr wchar_t kShareName[] = L"Local\\PixelCaptureCamera.1";

// Pictures are NV12, BT.709, limited range. Readers scale them to the size their program asked for.
inline constexpr int kWidth = 1920;
inline constexpr int kHeight = 1080;
inline constexpr int kLumaBytes = kWidth * kHeight;
inline constexpr int kPictureBytes = kLumaBytes * 3 / 2;
inline constexpr unsigned kSlots = 3;

// Times come from GetTickCount64, which all processes share.
inline constexpr uint64_t kWriterTimeoutMs = 2000;
inline constexpr uint64_t kReaderTimeoutMs = 1500;

struct alignas(8) Header {
    std::atomic<uint64_t> writerBeat;    // last sign of life of PixelCapture, 0: switched off
    std::atomic<uint64_t> reader30Beat;  // last time somebody took a picture at up to 30 per second
    std::atomic<uint64_t> reader60Beat;  // the same for more than 30 per second
    std::atomic<uint32_t> pictures;      // counts finished pictures
    std::atomic<uint32_t> latest;        // slot holding the newest one
    std::atomic<uint32_t> sequence[kSlots];  // odd while the slot is being written
};
static_assert(std::atomic<uint64_t>::is_always_lock_free && sizeof(Header) <= 4096);

inline constexpr size_t kHeaderBytes = 4096;
inline constexpr size_t kShareBytes = kHeaderBytes + size_t(kPictureBytes) * kSlots;

inline uint8_t* slot(Header* h, unsigned i) { return reinterpret_cast<uint8_t*>(h) + kHeaderBytes + size_t(kPictureBytes) * i; }

}  // namespace pc::camera
