#include "VirtualCamera.h"

#include "../camera/CameraShare.h"

#include <algorithm>
#include <array>
#include <vector>

extern "C" {
#include <libavutil/frame.h>
}

namespace pc {

using namespace camera;

CameraFeed::CameraFeed() {
    mapping_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, DWORD(kShareBytes), kShareName);
    if (mapping_) header_ = static_cast<Header*>(MapViewOfFile(mapping_, FILE_MAP_ALL_ACCESS, 0, 0, kShareBytes));
    if (!header_) {
        const DWORD error = GetLastError();
        if (mapping_) CloseHandle(mapping_);
        throw Error("The virtual camera could not be started: " + hresultText(HRESULT_FROM_WIN32(error)));
    }
    // Programs that already have the camera open keep this memory alive from an earlier run.
    header_->pictures = 0;
    for (auto& s : header_->sequence)
        if (s & 1) ++s;
}

CameraFeed::~CameraFeed() {
    header_->writerBeat = 0;
    header_->pictures = 0;
    // Nobody can look up what was on the screen after the camera is off.
    for (unsigned i = 0; i < kSlots; ++i) {
        ++header_->sequence[i];
        std::memset(slot(header_, i), 16, kLumaBytes);
        std::memset(slot(header_, i) + kLumaBytes, 128, kPictureBytes - kLumaBytes);
        ++header_->sequence[i];
    }
    UnmapViewOfFile(header_);
    CloseHandle(mapping_);
}

Size CameraFeed::size() { return {kWidth, kHeight}; }

int CameraFeed::wantedFps() const {
    const uint64_t now = GetTickCount64();
    const auto recent = [now](uint64_t beat) { return beat && now - std::min(beat, now) < kReaderTimeoutMs; };
    return recent(header_->reader60Beat) ? 60 : recent(header_->reader30Beat) ? 30 : 5;
}

bool CameraFeed::inUse() const { return wantedFps() > 5; }

void CameraFeed::beat() { header_->writerBeat.store(GetTickCount64(), std::memory_order_release); }

void CameraFeed::prepare(AVFrame& f) {
    slot_ = (header_->latest + 1) % kSlots;
    header_->sequence[slot_].fetch_add(1);  // odd: readers stay away
    uint8_t* memory = slot(header_, slot_);
    f.format = AV_PIX_FMT_NV12;
    f.width = kWidth;
    f.height = kHeight;
    f.data[0] = memory;
    f.data[1] = memory + kLumaBytes;
    f.linesize[0] = f.linesize[1] = kWidth;
}

void CameraFeed::publish() {
    header_->sequence[slot_].fetch_add(1);
    header_->latest = slot_;
    header_->pictures.fetch_add(1);
    ++published_;
    beat();
}

// ---------------------------------------------------------------- registration

namespace {

constexpr wchar_t kCategory[] = L"{860BB310-5D01-11D0-BD3B-00A0C911CE86}";  // video capture devices

struct Component {
    const wchar_t* classes;
    const wchar_t* file;
};
constexpr std::array<Component, 2> kComponents{{{L"Software\\Classes\\CLSID\\", L"PixelCaptureCamera64.dll"},
                                                {L"Software\\Classes\\WOW6432Node\\CLSID\\", L"PixelCaptureCamera32.dll"}}};

std::wstring classIdText() {
    wchar_t text[64];
    StringFromGUID2(kClassId, text, 64);
    return text;
}

bool elevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION e{};
    DWORD size = 0;
    const bool ok = GetTokenInformation(token, TokenElevation, &e, sizeof e, &size) && e.TokenIsElevated;
    CloseHandle(token);
    return ok;
}

void setValue(HKEY root, const std::wstring& key, const wchar_t* name, DWORD type, const void* data, size_t bytes) {
    const LSTATUS s = RegSetKeyValueW(root, key.c_str(), name, type, data, DWORD(bytes));
    if (s != ERROR_SUCCESS) throw Error("The virtual camera could not be registered: " + hresultText(HRESULT_FROM_WIN32(DWORD(s))));
}

void setText(HKEY root, const std::wstring& key, const wchar_t* name, const std::wstring& text) {
    setValue(root, key, name, REG_SZ, text.c_str(), (text.size() + 1) * sizeof(wchar_t));
}

// What IFilterMapper2::RegisterFilter would store: one output pin delivering NV12 video. That
// function itself only works with administrator rights.
std::vector<uint8_t> filterData() {
    std::vector<uint8_t> d;
    const auto number = [&d](uint32_t v) {
        for (int i = 0; i < 4; ++i) d.push_back(uint8_t(v >> (8 * i)));
    };
    const auto text = [&d](const char* s) {
        for (int i = 0; i < 4; ++i) d.push_back(uint8_t(s[i]));
    };
    for (const uint32_t v : {2u, 0x00200000u, 1u, 0u}) number(v);  // version, merit "do not use automatically", pins
    text("0pi3");
    for (const uint32_t v : {8u, 0u, 1u, 0u, 0u}) number(v);       // output, instances, types, mediums, category
    text("0ty3");
    for (const uint32_t v : {0u, 0x38u, 0x48u}) number(v);         // offsets of the two GUIDs below
    for (const char* fourcc : {"vids", "NV12"}) {
        text(fourcc);
        for (const int b : {0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}) d.push_back(uint8_t(b));
    }
    return d;
}

}  // namespace

std::filesystem::path cameraDirectory() {
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), DWORD(path.size())));
    return std::filesystem::path(path).parent_path() / L"camera";
}

void installCamera(const std::filesystem::path& directory) {
    const HKEY root = elevated() ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
    const auto id = classIdText();
    const auto data = filterData();
    for (const auto& c : kComponents) {
        const auto file = directory / c.file;
        if (!std::filesystem::exists(file)) throw Error("A part of the virtual camera is missing: " + toUtf8(file.wstring()));
        const std::wstring key = c.classes + id;
        setText(root, key, nullptr, kDeviceName);
        setText(root, key + L"\\InprocServer32", nullptr, file.wstring());
        setText(root, key + L"\\InprocServer32", L"ThreadingModel", L"Both");
        const std::wstring device = std::wstring(c.classes) + kCategory + L"\\Instance\\" + id;
        setText(root, device, L"FriendlyName", kDeviceName);
        setText(root, device, L"CLSID", id);
        setValue(root, device, L"FilterData", REG_BINARY, data.data(), data.size());
    }
    logInfo("Virtual camera registered from {}", toUtf8(directory.wstring()));
}

void removeCamera() {
    const auto id = classIdText();
    for (const HKEY root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        if (root == HKEY_LOCAL_MACHINE && !elevated()) continue;
        for (const auto& c : kComponents) {
            RegDeleteTreeW(root, (std::wstring(c.classes) + kCategory + L"\\Instance\\" + id).c_str());
            RegDeleteTreeW(root, (c.classes + id).c_str());
        }
    }
}

bool cameraInstalled(const std::filesystem::path& directory) {
    const auto id = classIdText();
    return std::ranges::all_of(kComponents, [&](const Component& c) {
        for (const HKEY root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
            wchar_t path[1024];
            DWORD bytes = sizeof path;
            if (RegGetValueW(root, (c.classes + id + L"\\InprocServer32").c_str(), nullptr, RRF_RT_REG_SZ, nullptr, path, &bytes) != ERROR_SUCCESS) continue;
            DWORD size = 0;
            const auto device = std::wstring(c.classes) + kCategory + L"\\Instance\\" + id;
            if (RegGetValueW(root, device.c_str(), L"CLSID", RRF_RT_REG_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS) continue;
            std::error_code ec;
            return std::filesystem::equivalent(path, directory / c.file, ec);
        }
        return false;
    });
}

}  // namespace pc
