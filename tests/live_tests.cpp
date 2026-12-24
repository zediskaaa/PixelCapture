// Records a known test pattern from the real screen and compares the decoded file with the pattern.
// Shows a window on the primary display and plays very quiet beeps, so it is not part of `ctest`.
//
//   live_tests quality [FILTER] | capture | pacing [FPS...] | sync SECONDS | endurance SECONDS [record options]
#include "TestKit.h"

#include "RecordingSession.h"

#include <windows.h>
#include <mmsystem.h>

#include <audioclient.h>
#include <mmdeviceapi.h>

#include <algorithm>
#include <map>
#include <set>

using namespace pc;
namespace fs = std::filesystem;

namespace {

constexpr int kDynamicTop = 48;    // barcode, flash patch
constexpr int kLaneHeight = 64;    // moving box, directly below
constexpr int kStaticTop = kDynamicTop + kLaneHeight;
constexpr int kBits = 24, kCell = 20;

// Text, hairlines, gradients and colour patches, drawn once with GDI.
std::vector<uint32_t> drawStatic(int w, int h) {
    BITMAPINFO bi{{sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB}};
    void* bits = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bitmap = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    SelectObject(dc, bitmap);
    const auto fill = [&](RECT r, COLORREF c) { SetBkColor(dc, c); ExtTextOutW(dc, 0, 0, ETO_OPAQUE, &r, nullptr, 0, nullptr); };
    fill({0, 0, w, h}, RGB(30, 30, 34));
    static const wchar_t* code[] = {
        L"template <class T> auto clamp(T value, T low, T high) -> T { return std::min(std::max(value, low), high); }  // 0O1lI|",
        L"SELECT id, name, created_at FROM recordings WHERE fps >= 60 AND codec IN ('h264', 'hevc') ORDER BY created_at DESC;",
        L"const url = `https://example.com/api/v2/items?limit=${limit}&offset=${page * limit}`; await fetch(url, { method: 'GET' });",
    };
    const COLORREF colours[] = {RGB(220, 220, 220), RGB(86, 156, 214), RGB(206, 145, 120), RGB(255, 60, 60), RGB(80, 220, 120), RGB(200, 120, 255)};
    SetBkMode(dc, TRANSPARENT);
    int y = kStaticTop + 6, n = 0;
    const int textBottom = kStaticTop + (h - kStaticTop) * 6 / 10;
    for (int round = 0; y < textBottom - 20; ++round)
        for (const int px : {11, 12, 13, 15, 18}) {
            if (y > textBottom - 20) break;
            HFONT font = CreateFontW(-px, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, round % 2 ? ANTIALIASED_QUALITY : CLEARTYPE_NATURAL_QUALITY, 0, L"Consolas");
            HGDIOBJ old = SelectObject(dc, font);
            SetTextColor(dc, colours[n % 6]);
            for (int x = 8; x < w; x += w / 2) TextOutW(dc, x, y, code[n % 3], int(wcslen(code[n % 3])));
            SelectObject(dc, old);
            DeleteObject(font);
            y += px + 5;
            ++n;
        }
    GdiFlush();
    auto* px = static_cast<uint32_t*>(bits);
    const int band = (h - textBottom) / 4;
    for (int yy = textBottom; yy < h; ++yy)
        for (int x = 0; x < w; ++x) {
            uint32_t& p = px[size_t(yy) * w + x];
            const int row = (yy - textBottom) / band;
            if (row == 0) {  // one pixel lines and checkerboard
                const bool on = x < w / 3 ? (x & 1) : x < w * 2 / 3 ? (yy & 1) : ((x ^ yy) & 1);
                p = on ? 0xFFFFFF : 0;
            } else if (row == 1) {  // grey and colour ramps
                const uint32_t v = uint32_t(x * 255 / (w - 1));
                p = yy < textBottom + band * 3 / 2 ? v * 0x010101 : (v << 16) | ((255 - v) << 8) | 0x40;
            } else {  // flat patches
                static constexpr uint32_t c[] = {0xFF0000, 0x00FF00, 0x0000FF, 0xFFFF00, 0x00FFFF, 0xFF00FF, 0xFFFFFF, 0x808080, 0x1E1E22, 0x8B6CF0, 0xE5484D, 0x3C78B4};
                p = c[(x * 12 / w + (row - 2) * 5) % 12];
            }
        }
    std::vector<uint32_t> out(px, px + size_t(w) * h);
    DeleteDC(dc);
    DeleteObject(bitmap);
    return out;
}

class Pattern {
public:
    Pattern(Rect area, bool withAudio) : area_(area), pixels_(drawStatic(area.width, area.height)) {
        ready_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        thread_ = std::thread([this] { run(); });
        if (withAudio) audio_ = std::thread([this] { playBeeps(); });
        WaitForSingleObject(ready_, 5000);
        Sleep(250);
    }
    ~Pattern() {
        stop_ = true;
        thread_.join();
        if (audio_.joinable()) audio_.join();
        CloseHandle(ready_);
    }
    const std::vector<uint32_t>& pixels() const { return pixels_; }
    double presentRate() const { return double(frames_) * kTicksPerSecond / double(std::max<Ticks>(nowTicks() - started_, 1)); }
    // When each flash reached the display and each beep the audio device.
    std::vector<Ticks> flashTimes() const { std::lock_guard l(mutex_); return flashTimes_; }
    std::vector<Ticks> toneTimes() const { std::lock_guard l(mutex_); return toneTimes_; }

private:
    void run() {
        ComScope com;
        WNDCLASSW wc{};
        wc.lpfnWndProc = [](HWND w, UINT m, WPARAM a, LPARAM b) -> LRESULT { return m == WM_NCHITTEST ? HTTRANSPARENT : DefWindowProcW(w, m, a, b); };
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"PixelCapturePattern";
        RegisterClassW(&wc);
        HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_APPWINDOW, wc.lpszClassName, L"PixelCapture test pattern", WS_POPUP, area_.x, area_.y,
                                      area_.width, area_.height, nullptr, nullptr, wc.hInstance, nullptr);
        ShowWindow(window, SW_SHOWNOACTIVATE);
        const auto gpu = GraphicsDevice::create();
        ComPtr<IDXGIFactory2> factory;
        checkHr(gpu->adapter()->GetParent(IID_PPV_ARGS(&factory)), "factory");
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        ComPtr<IDXGISwapChain1> chain;
        checkHr(factory->CreateSwapChainForHwnd(gpu->device(), window, &desc, nullptr, nullptr, &chain), "swap chain");
        D3D11_TEXTURE2D_DESC td{};
        td.Width = UINT(area_.width);
        td.Height = UINT(area_.height);
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA init{pixels_.data(), UINT(area_.width * 4), 0};
        ComPtr<ID3D11Texture2D> picture;
        checkHr(gpu->device()->CreateTexture2D(&td, &init, &picture), "pattern texture");
        ComPtr<ID3D11DeviceContext1> ctx;
        gpu->context()->QueryInterface(IID_PPV_ARGS(&ctx));
        started_ = nowTicks();
        bool wasFlash = false;
        UINT flashPresent = 0;
        while (!stop_) {
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
            ComPtr<ID3D11Texture2D> back;
            ComPtr<ID3D11RenderTargetView> rtv;
            chain->GetBuffer(0, IID_PPV_ARGS(&back));
            gpu->device()->CreateRenderTargetView(back.Get(), nullptr, &rtv);
            ctx->CopyResource(back.Get(), picture.Get());
            const uint32_t n = frames_;
            const auto rect = [&](int x, int y, int w, int h, float v) {
                const float c[] = {v, v, v, 1};
                const D3D11_RECT r{x, y, x + w, y + h};
                ctx->ClearView(rtv.Get(), c, &r, 1);
            };
            rect(0, 0, area_.width, kStaticTop, 0.1f);
            for (int b = 0; b < kBits; ++b) rect(8 + b * kCell, 8, kCell, 32, (n >> b) & 1 ? 1.0f : 0.0f);
            rect(int(n * 7 % uint32_t(area_.width - 48)), kDynamicTop + 8, 48, 48, 0.9f);
            const Ticks tone = toneAt_, now = nowTicks();
            const bool flash = tone && now >= tone && now < tone + 120 * kTicksPerMs;
            rect(area_.width - 48, 0, 48, 48, flash ? 1.0f : 0.0f);
            chain->Present(1, 0);
            if (flash && !wasFlash) chain->GetLastPresentCount(&flashPresent);
            wasFlash = flash;
            DXGI_FRAME_STATISTICS st{};
            if (flashPresent && SUCCEEDED(chain->GetFrameStatistics(&st)) && st.PresentCount >= flashPresent) {
                std::lock_guard l(mutex_);
                // Later pictures may be on screen by now; step back one refresh for each.
                flashTimes_.push_back(qpcToTicks(st.SyncQPCTime.QuadPart) - Ticks(double(st.PresentCount - flashPresent) * kTicksPerSecond / refresh_));
                flashPresent = 0;
            }
            ++frames_;
            if (n == 2) SetEvent(ready_);
        }
        DestroyWindow(window);
    }

    // A 2 kHz beep every second at -40 dB. Publishes when each one passes the audio clock.
    void playBeeps() {
        ComScope com;
        MmcssScope priority(L"Audio");
        ComPtr<IMMDeviceEnumerator> e;
        ComPtr<IMMDevice> device;
        ComPtr<IAudioClient> client;
        ComPtr<IAudioRenderClient> render;
        ComPtr<IAudioClock> clock;
        checkHr(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&e)), "enumerator");
        checkHr(e->GetDefaultAudioEndpoint(eRender, eConsole, &device), "render device");
        checkHr(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client), "client");
        WAVEFORMATEX* mix = nullptr;
        client->GetMixFormat(&mix);
        checkHr(client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, 60 * kTicksPerMs, 0, mix, nullptr), "render stream");
        client->GetService(IID_PPV_ARGS(&render));
        client->GetService(IID_PPV_ARGS(&clock));
        UINT32 size = 0;
        client->GetBufferSize(&size);
        const uint64_t rate = mix->nSamplesPerSec;
        uint64_t written = 0, frequency = 1;
        clock->GetFrequency(&frequency);
        const auto feed = [&] {
            UINT32 padding = 0;
            client->GetCurrentPadding(&padding);
            const UINT32 n = size - padding;
            BYTE* data = nullptr;
            if (!n || FAILED(render->GetBuffer(n, &data))) return;
            auto* out = reinterpret_cast<float*>(data);
            for (UINT32 i = 0; i < n; ++i, ++written) {
                const uint64_t phase = written % rate;
                const float v = written >= rate && phase < rate / 10 ? 0.01f * std::sin(6.2831853f * 2000 * float(phase) / float(rate)) : 0.0f;
                for (int c = 0; c < mix->nChannels; ++c) *out++ = v;
            }
            render->ReleaseBuffer(n, 0);
        };
        feed();
        client->Start();
        while (!stop_) {
            feed();
            UINT64 position = 0, qpc = 0;
            if (SUCCEEDED(clock->GetPosition(&position, &qpc)) && position) {
                const double played = double(position) / double(frequency);
                // The beep that is sounding now, or the next one.
                const double next = std::max(1.0, std::floor(played + 0.88));
                toneAt_ = Ticks(qpc) + Ticks((next - played) * kTicksPerSecond);
                std::lock_guard l(mutex_);
                if (toneTimes_.empty() || toneAt_ - toneTimes_.back() > kTicksPerSecond / 2) toneTimes_.push_back(toneAt_);
                else toneTimes_.back() = toneAt_;
            }
            Sleep(5);
        }
        client->Stop();
        CoTaskMemFree(mix);
    }

    Rect area_;
    const double refresh_ = findDisplay(L"")->refreshHz;
    std::vector<uint32_t> pixels_;
    std::atomic<bool> stop_ = false;
    std::atomic<uint32_t> frames_ = 0;
    std::atomic<Ticks> toneAt_ = 0;
    std::atomic<Ticks> started_ = 0;
    mutable std::mutex mutex_;
    std::vector<Ticks> flashTimes_, toneTimes_;
    HANDLE ready_ = nullptr;
    std::thread thread_, audio_;
};

fs::path outputDir() {
    const auto dir = fs::current_path() / L"test-output";
    fs::create_directories(dir);
    return dir;
}

RecordingConfig baseConfig(Rect area) {
    RecordingConfig c;
    c.target.kind = SourceKind::Region;
    c.target.region = area;
    c.captureCursor = false;
    c.audio.system.enabled = false;
    c.outputDir = outputDir();
    c.filePrefix = L"live";
    return c;
}

std::vector<EncoderInfo> workingEncoders() {
    static const auto list = [] {
        const auto l = probeEncoders();
        return l;
    }();
    return list;
}

RecordingResult record(const RecordingConfig& c, double seconds, std::string* label = nullptr, const std::function<void(RecordingSession&)>& during = {}) {
    RecordingSession s(c, workingEncoders(), nullptr, outputDir() / L"journal",
                       [](RecordingSession::Event, const std::string& m) { printf("    note: %s\n", m.c_str()); });
    if (label) *label = s.plan().label();
    if (during) during(s);
    while (s.seconds() < seconds) Sleep(2);
    return s.stop();
}

uint32_t readBarcode(const std::vector<uint8_t>& bgra, int width) {
    uint32_t n = 0;
    for (int b = 0; b < kBits; ++b)
        if (bgra[(size_t(24) * width + 8 + b * kCell + kCell / 2) * 4 + 1] > 128) n |= 1u << b;
    return n;
}

struct Difference { double psnr, textPsnr, worst999; int worst; bool identical; double patch; double luma; };

// Error of the brightness plane inside the text area, in dB. Text edges live in the luma plane, which
// 4:2:0 keeps at full resolution, so this isolates encoder loss from chroma subsampling.
double lumaPsnr(const AVFrame* f, const std::vector<uint32_t>& want) {
    const int h = f->height, w = f->width, bottom = kStaticTop + (h - kStaticTop) * 6 / 10;
    double sum = 0;
    for (int y = kStaticTop; y < bottom; ++y)
        for (int x = 0; x < w; ++x) {
            const uint32_t p = want[size_t(y) * w + x];
            const double l = 16 + 219 * (0.2126 * ((p >> 16) & 0xFF) + 0.7152 * ((p >> 8) & 0xFF) + 0.0722 * (p & 0xFF)) / 255;
            const double d = f->data[0][y * f->linesize[0] + x] - std::floor(l + 0.5);
            sum += d * d;
        }
    return sum == 0 ? 99 : 10 * std::log10(219.0 * 219.0 * w * (bottom - kStaticTop) / sum);
}

Difference compare(const std::vector<uint8_t>& got, const std::vector<uint32_t>& want, int w, int h) {
    double sum = 0, textSum = 0;
    size_t count = 0, textCount = 0;
    std::array<size_t, 256> histogram{};
    const int textBottom = kStaticTop + (h - kStaticTop) * 6 / 10, band = (h - textBottom) / 4;
    for (int y = kStaticTop; y < h; ++y)
        for (int x = 0; x < w; ++x)
            for (int c = 0; c < 3; ++c) {
                const int d = std::abs(int(got[(size_t(y) * w + x) * 4 + c]) - int((want[size_t(y) * w + x] >> (c * 8)) & 0xFF));
                sum += d * d;
                ++count;
                ++histogram[size_t(d)];
                if (y < textBottom) { textSum += d * d; ++textCount; }
            }
    Difference r{};
    const auto psnr = [](double s, size_t n) { return s == 0 ? 99.0 : 10 * std::log10(255.0 * 255.0 * double(n) / s); };
    r.psnr = psnr(sum, count);
    r.textPsnr = psnr(textSum, textCount);
    r.identical = sum == 0;
    size_t seen = 0;
    for (int d = 255; d >= 0; --d) {
        if (histogram[size_t(d)] && !r.worst) r.worst = d;
        seen += histogram[size_t(d)];
        if (seen * 1000 >= count) { r.worst999 = d; break; }
    }
    // Colour error in the middle of the flat patches: shows matrix or range mistakes.
    for (int row = 2; row < 4; ++row)
        for (int i = 0; i < 12; ++i) {
            const size_t at = size_t(textBottom + band * row + band / 2) * w + size_t(w) * (2 * i + 1) / 24;
            for (int c = 0; c < 3; ++c) r.patch = std::max(r.patch, std::abs(double(got[at * 4 + c]) - double((want[at] >> (c * 8)) & 0xFF)));
        }
    return r;
}

// ---------------------------------------------------------------- tests

int g_failures = 0;
void expect(bool ok, const char* what) {
    if (ok) return;
    ++g_failures;
    printf("    FAILED: %s\n", what);
}

Difference recordAndCompare(const RecordingConfig& c, const Pattern& pattern, double seconds, RecordingResult& result, std::string& label) {
    result = record(c, seconds, &label);
    const int w = c.target.region.width, h = c.target.region.height;
    std::vector<uint8_t> last;
    int frames = 0;
    double luma = 99;
    test::decodeFile(result.file, [&](const AVFrame* f, double) {
        // Late enough for rate control to have settled; every later picture has the same quality.
        if (++frames != int(seconds * c.fps * 0.7)) return;
        last = test::toBgra(f);
        if (c.quality != Quality::TrueLossless) luma = lumaPsnr(f, pattern.pixels());
    });
    Difference d{};
    if (last.size() == size_t(w) * h * 4) d = compare(last, pattern.pixels(), w, h);
    d.luma = luma;
    if (last.size() != size_t(w) * h * 4) expect(false, "decoded size differs from the recorded area");
    std::error_code ec;
    fs::remove(result.file, ec);
    return d;
}

void testQuality(const std::string& filter) {
    const Rect area{0, 0, 1280, 720};
    Pattern pattern(area, false);
    struct Row { VideoCodec codec; EncoderBackend backend; Quality quality; ChromaMode chroma; double minLuma, minRgb; };
    using enum Quality;
    const auto cpu = EncoderBackend::Software;
    std::vector<Row> rows;
    EncoderBackend hardware = EncoderBackend::Software;
    for (const auto& e : workingEncoders())
        if (e.available && e.backend != cpu) hardware = e.backend;
    if (hardware != cpu)
        for (const auto codec : {VideoCodec::H264, VideoCodec::Hevc})
            for (const auto& [q, luma] : {std::pair{Standard, 36.0}, {High, 39.0}, {Ultra, 42.0}, {VisuallyLossless, 45.0}})
                rows.push_back({codec, hardware, q, ChromaMode::Yuv420, luma, 0});
    rows.push_back({VideoCodec::H264, cpu, High, ChromaMode::Yuv420, 39, 0});
    rows.push_back({VideoCodec::Av1, cpu, High, ChromaMode::Yuv420, 39, 0});
    rows.push_back({VideoCodec::H264, cpu, High, ChromaMode::Yuv444, 39, 36});
    rows.push_back({VideoCodec::H264, cpu, VisuallyLossless, ChromaMode::Yuv444, 45, 42});
    rows.push_back({VideoCodec::Hevc, cpu, High, ChromaMode::Yuv444, 39, 36});
    for (const auto codec : {VideoCodec::H264, VideoCodec::Hevc, VideoCodec::Ffv1}) rows.push_back({codec, cpu, TrueLossless, ChromaMode::Rgb, 99, 99});

    printf("%-46s %8s %8s %8s %6s %5s %6s %9s %5s\n", "encoder", "luma dB", "RGB dB", "text RGB", "99.9%", "max", "patch", "Mbit/s", "drops");
    std::map<std::pair<int, int>, double> previous;
    for (const auto& r : rows) {
        if (!filter.empty() && makePlan(r.codec, r.backend, r.quality, r.chroma, 60).label().find(filter) == std::string::npos) continue;
        auto c = baseConfig(area);
        c.codec = r.codec;
        c.backend = r.backend;
        c.quality = r.quality;
        c.chroma = r.chroma;
        RecordingResult result;
        std::string label;
        const auto d = recordAndCompare(c, pattern, 1.5, result, label);
        printf("%-46s %8.2f %8.2f %8.2f %6.0f %5d %6.1f %9.2f %5llu\n", (std::string(displayName(r.quality)) + ", " + label.substr(0, label.find(" ("))
               + " " + displayName(r.backend) + " " + displayName(r.chroma)).c_str(), d.luma, d.psnr, d.textPsnr, d.worst999, d.worst, d.patch,
               result.totals.bitrateMbps, result.totals.droppedFrames);
        fflush(stdout);
        expect(result.ok, result.problem.c_str());
        expect(d.luma >= r.minLuma && d.textPsnr >= r.minRgb, "picture quality below the expected minimum");
        expect(d.patch <= (r.chroma == ChromaMode::Yuv420 || r.chroma == ChromaMode::Yuv444 ? 6 : 0), "flat colours changed");
        if (r.quality == TrueLossless) expect(d.identical, "lossless recording is not identical to the screen");
        if (r.chroma == ChromaMode::Yuv420 && r.backend == hardware) {
            auto& best = previous[{int(r.codec), int(r.backend)}];
            expect(d.luma > best, "a higher preset has to look better");
            best = d.luma;
        }
    }
}

// Every capture path has to deliver the same, unscaled pixels.
void testCapture() {
    const Rect area{64, 40, 1181, 701};  // odd on purpose
    Pattern pattern(area, false);
    HWND window = FindWindowW(L"PixelCapturePattern", nullptr);
    const auto run = [&](const char* name, RecordingConfig c, bool wantIdentical) {
        c.quality = Quality::TrueLossless;
        const auto region = c.target.region;
        c.target.region = area;
        RecordingResult r;
        std::string label;
        auto recording = c;
        recording.target.region = region;
        r = record(recording, 1.0, &label);
        std::vector<uint8_t> last;
        Size size;
        test::decodeFile(r.file, [&](const AVFrame* f, double) { last = test::toBgra(f); size = {f->width, f->height}; });
        const bool sizeOk = size == Size{area.width, area.height};
        const auto d = sizeOk ? compare(last, pattern.pixels(), area.width, area.height) : Difference{};
        printf("%-34s %dx%d  %s\n", name, size.width, size.height, d.identical ? "identical to the screen" : std::format("PSNR {:.1f} dB", d.psnr).c_str());
        expect(sizeOk, "wrong output size");
        expect(!wantIdentical || d.identical, "pixels differ");
        std::error_code ec;
        fs::remove(r.file, ec);
    };
    auto c = baseConfig(area);
    c.method = CaptureMethod::DesktopDuplication;
    run("region, Desktop Duplication", c, true);
    c.method = CaptureMethod::GraphicsCapture;
    run("region, Windows Graphics Capture", c, true);
    c.target.kind = SourceKind::Window;
    c.target.window = window;
    run("window, Windows Graphics Capture", c, true);
}

// An ordinary window with a border, minimised from the start. Its stripes are one pixel wide, so the
// slightest scaling blurs them.
class PlainWindow {
public:
    explicit PlainWindow(bool maximised) {
        std::atomic<HWND> made = nullptr;
        thread_ = std::thread([&made, maximised] {
            WNDCLASSW wc{};
            wc.lpfnWndProc = [](HWND w, UINT m, WPARAM a, LPARAM b) -> LRESULT {
                if (m == WM_DESTROY) PostQuitMessage(0);
                return DefWindowProcW(w, m, a, b);
            };
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpszClassName = L"PixelCapturePlain";
            uint32_t stripes[64];
            for (int i = 0; i < 64; ++i) stripes[i] = i % 2 ? 0xC87828 : 0;
            const HBITMAP bitmap = CreateBitmap(8, 8, 1, 32, stripes);
            wc.hbrBackground = CreatePatternBrush(bitmap);
            DeleteObject(bitmap);
            RegisterClassW(&wc);
            const HWND w = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_APPWINDOW, wc.lpszClassName, L"PixelCapture plain window", WS_OVERLAPPEDWINDOW, 80, 60, 700, 500,
                                           nullptr, nullptr, wc.hInstance, nullptr);
            WINDOWPLACEMENT p{sizeof p};
            GetWindowPlacement(w, &p);
            p.showCmd = SW_SHOWMINNOACTIVE;
            if (maximised) p.flags = WPF_RESTORETOMAXIMIZED;
            SetWindowPlacement(w, &p);
            made = w;
            MSG m;
            while (GetMessageW(&m, nullptr, 0, 0) > 0) DispatchMessageW(&m);
        });
        while (!made) Sleep(1);
        handle = made;
    }
    ~PlainWindow() {
        PostMessageW(handle, WM_CLOSE, 0, 0);
        thread_.join();
    }
    HWND handle = nullptr;

private:
    std::thread thread_;
};

// A window that is minimised when it is chosen has no picture and no real size yet. The preview has
// to take both over when it opens, and follow later changes.
void testWindow() {
    const auto config = [](HWND w) {
        auto c = baseConfig({});
        c.target.kind = SourceKind::Window;
        c.target.window = w;
        return c;
    };
    const auto even = [](HWND w) {
        const Rect r = windowFrame(w);
        return Size{r.width & ~1, r.height & ~1};
    };
    for (const bool maximised : {false, true}) {
        PlainWindow window(maximised);
        std::mutex mutex;
        Size size;
        bool minimised = false;
        int calls = 0;
        CapturePipeline::Events events;
        events.viewChanged = [&](Size s, bool m) {
            std::lock_guard lock(mutex);
            size = s;
            minimised = m;
            ++calls;
        };
        const auto wait = [&](bool wantMinimised) {
            for (int i = 0; i < 300; ++i, Sleep(10)) {
                std::lock_guard lock(mutex);
                if (calls && minimised == wantMinimised && (wantMinimised || size == even(window.handle))) return true;
            }
            return false;
        };
        const auto target = std::make_shared<PreviewTarget>();
        target->visible = true;  // draws even without a surface
        CapturePipeline preview(config(window.handle), openCaptureSource(config(window.handle), 0), target, events);
        preview.start(nullptr, nullptr, {});
        expect(wait(true), "the minimised window was not reported");
        const HWND foreground = GetForegroundWindow();
        openMinimisedWindow(window.handle);
        expect(wait(false), "the picture did not take the size of the opened window");
        printf("%-10s opened          %dx%d%s\n", maximised ? "maximised" : "normal", size.width, size.height, IsZoomed(window.handle) ? " (maximised)" : "");
        expect(bool(IsZoomed(window.handle)) == maximised, "the window did not open the way it was before");
        expect(GetForegroundWindow() == foreground, "opening the window took the focus");
        const auto colour = [&] {
            const auto file = outputDir() / L"window.png";
            std::atomic<int> done = 0;
            preview.requestScreenshot(file, [&](const auto&, const std::string& e) { done = e.empty() ? 1 : 2; });
            for (int i = 0; i < 300 && !done; ++i) Sleep(10);
            std::error_code ec;
            fs::remove(file, ec);
            return done == 1;
        };
        expect(colour(), "no screenshot of the opened window");
        if (maximised) continue;
        SetWindowPos(window.handle, nullptr, 0, 0, 901, 420, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        Sleep(100);
        expect(wait(false), "the picture did not follow a larger window");
        printf("%-10s resized         %dx%d\n", "", size.width, size.height);
        ShowWindow(window.handle, SW_SHOWMINNOACTIVE);
        expect(wait(true), "minimising was not reported");
        expect(size.width > 800, "minimising changed the size of the picture");
        openMinimisedWindow(window.handle);
        Sleep(400);
        expect(wait(false), "the picture has the wrong size after minimising and opening");
        ShowWindow(window.handle, SW_SHOWMINNOACTIVE);
        preview.stop();

        // Started on the minimised window: opened first, recorded in its real size without scaling.
        auto lossless = config(window.handle);
        lossless.quality = Quality::TrueLossless;
        lossless.chroma = ChromaMode::Rgb;
        for (const auto& c : {config(window.handle), lossless}) {
            ShowWindow(window.handle, SW_SHOWMINNOACTIVE);
            // Minimised and opened once more in the middle.
            const auto r = record(c, 2.0, nullptr, [&](RecordingSession&) {
                Sleep(300);
                ShowWindow(window.handle, SW_SHOWMINNOACTIVE);
                Sleep(400);
                openMinimisedWindow(window.handle);
            });
            expect(r.ok, "the recording did not survive minimising the window");
            Size recorded;
            int sharp = 0;
            test::decodeFile(r.file, [&](const AVFrame* f, double) {
                recorded = {f->width, f->height};
                const auto px = test::toBgra(f);
                const uint8_t* row = &px[size_t(f->height / 2) * f->width * 4];
                sharp = 0;
                for (int x = 100; x < 500; ++x) sharp += std::abs(int(row[x * 4 + 1]) - int(row[x * 4 + 5])) >= 110;  // green: 0 next to 120
            });
            const bool exact = c.quality == Quality::TrueLossless;
            const Rect frame = windowFrame(window.handle);
            printf("%-10s recorded %s %dx%d, %d of 400 stripes sharp\n", "", exact ? "lossless" : "default ", recorded.width, recorded.height, sharp);
            expect(recorded == (exact ? Size{frame.width, frame.height} : even(window.handle)), "the recording does not have the size of the window");
            expect(sharp == 400, "the recording is scaled");
            std::error_code ec;
            fs::remove(r.file, ec);
        }
    }
}

struct Pacing { int frames = 0; int unique = 0; int backwards = 0; std::map<uint32_t, int> steps; double worstGap = 0; };

Pacing analysePacing(const fs::path& file, int width, int fps) {
    Pacing p;
    uint32_t last = 0;
    double lastTime = -1;
    test::decodeFile(file, [&](const AVFrame* f, double t) {
        // Luma alone holds the barcode; skipping the colour conversion keeps the analysis fast.
        uint32_t n = 0;
        for (int b = 0; b < kBits; ++b) n |= uint32_t(f->data[0][24 * f->linesize[0] + 8 + b * kCell + kCell / 2] > 128) << b;
        if (p.frames++) {
            if (n < last) ++p.backwards;
            else ++p.steps[n - last];
            p.unique += n != last;
            p.worstGap = std::max(p.worstGap, (t - lastTime) * fps);
        } else {
            p.unique = 1;
        }
        last = n;
        lastTime = t;
    });
    return p;
}

void testPacing(const std::vector<int>& rates) {
    const auto display = findDisplay(L"");
    const Rect area{0, 0, display->rect.width, display->rect.height};
    Pattern pattern(area, false);
    Sleep(500);
    printf("pattern: %dx%d, %.1f new pictures per second on a %.0f Hz display\n", area.width, area.height, pattern.presentRate(), display->refreshHz);
    printf("%5s %8s %8s %8s %8s %7s %6s %6s %7s  %s\n", "fps", "frames", "expected", "unique/s", "dropped", "gap", "cpu%", "gpu%", "RAM MB", "source pictures between frames");
    for (const int fps : rates) {
        auto c = baseConfig(area);
        c.target.kind = SourceKind::Display;
        c.fps = fps;
        constexpr double seconds = 4;
        const auto r = record(c, seconds);
        const auto p = analysePacing(r.file, area.width, fps);
        std::string steps;
        for (const auto& [step, count] : p.steps) steps += std::format("{}:{} ", step, count);
        printf("%5d %8d %8.0f %8.1f %8llu %7.2f %6.1f %6.1f %7.0f  %s\n", fps, p.frames, r.totals.seconds * fps, p.unique / r.totals.seconds,
               r.totals.droppedFrames, p.worstGap, r.totals.system.cpuPercent, r.totals.system.gpuPercent, double(r.totals.system.privateBytes) / 1048576, steps.c_str());
        fflush(stdout);
        expect(r.ok, r.problem.c_str());
        expect(p.backwards == 0, "pictures out of order");
        expect(std::abs(p.frames + int(r.totals.droppedFrames) - r.totals.seconds * fps) <= 2, "frame count does not match the duration");
        const double reachable = std::min(double(fps), display->refreshHz);
        expect(p.unique / r.totals.seconds > reachable * 0.95, "less than 95 % of the possible distinct pictures");
        std::error_code ec;
        fs::remove(r.file, ec);
    }
}

// Compares when the flash becomes visible with when the beep becomes audible.
void testSync(double seconds) {
    const Rect area{0, 0, 640, 360};
    Pattern pattern(area, true);
    Sleep(1500);
    auto c = baseConfig(area);
    c.audio.system.enabled = true;
    c.quality = Quality::Standard;
    const double pauseAt = seconds / 2;
    Ticks originBefore = 0, originAfter = 0;  // performance counter value of media time 0
    const auto origin = [](RecordingSession& s) { return nowTicks() - Ticks(s.seconds() * kTicksPerSecond); };
    const auto r = record(c, seconds, nullptr, [&](RecordingSession& s) {
        while (s.seconds() < pauseAt) Sleep(2);
        originBefore = origin(s);
        s.pause();
        Sleep(2370);  // deliberately no whole number of seconds
        s.resume();
        originAfter = origin(s);
    });
    std::vector<double> flashes, beeps;
    bool lit = true;
    const auto audio = test::decodeFile(r.file, [&](const AVFrame* f, double t) {
        const bool now = f->data[0][24 * f->linesize[0] + area.width - 24] > 128;
        if (now && !lit) flashes.push_back(t);
        lit = now;
    }, true);
    expect(audio.size() == 1, "one audio track expected");
    if (audio.empty()) return;
    const auto& a = audio[0];
    // Energy around 2 kHz in 2 ms windows, so other sounds on the computer hardly matter.
    const int window = a.rate / 500;
    std::vector<float> level;
    for (size_t i = 0; i + size_t(window) <= a.left.size(); i += size_t(window)) {
        double re = 0, im = 0;
        for (int k = 0; k < window; ++k) {
            const double phase = 6.283185307 * 2000 * k / a.rate;
            re += a.left[i + size_t(k)] * std::cos(phase);
            im += a.left[i + size_t(k)] * std::sin(phase);
        }
        level.push_back(float(std::sqrt(re * re + im * im) / window));
    }
    auto sorted = level;
    std::sort(sorted.begin(), sorted.end());
    const float threshold = sorted[sorted.size() * 97 / 100] * 0.4f;
    double quietSince = 0;
    for (size_t i = 0; i < level.size(); ++i) {
        const double t = a.start + double(i * size_t(window)) / a.rate;
        if (level[i] > threshold) {
            if (t - quietSince > 0.3) beeps.push_back(t);
            quietSince = t;
        }
    }
    double worst = 0, before = 0, after = 0;
    int nBefore = 0, nAfter = 0;
    for (const double b : beeps) {
        const auto it = std::min_element(flashes.begin(), flashes.end(), [&](double l, double q) { return std::abs(l - b) < std::abs(q - b); });
        if (it == flashes.end() || std::abs(*it - b) > 0.3 || std::abs(b - pauseAt) < 0.35) continue;
        const double ms = (*it - b) * 1000;
        worst = std::max(worst, std::abs(ms));
        (b < pauseAt ? before : after) += ms;
        ++(b < pauseAt ? nBefore : nAfter);
    }
    before /= std::max(nBefore, 1);
    after /= std::max(nAfter, 1);
    printf("%.0f s with a pause: %zu flashes, %zu beeps, %d matched\n", r.totals.seconds, flashes.size(), beeps.size(), nBefore + nAfter);
    printf("picture minus sound: %.1f ms before the pause, %.1f ms after it, worst %.1f ms (includes the pattern reacting late to its own beep)\n", before, after, worst);
    // The same events against the display and audio clocks: how late does each stream record them?
    const auto lateness = [&](const std::vector<double>& recorded, const std::vector<Ticks>& real, double limit) {
        double sum = 0, low = 1e9, high = -1e9;
        int n = 0;
        for (const double t : recorded)
            for (const Ticks q : real) {
                const double ms = (t - double(q - (t < pauseAt ? originBefore : originAfter)) / kTicksPerSecond) * 1000;
                if (std::abs(ms) > 200 || std::abs(t - pauseAt) < 0.35) continue;
                sum += ms; low = std::min(low, ms); high = std::max(high, ms);
                ++n;
            }
        expect(n >= int(seconds * 0.8), "too few events found");
        expect(std::max(std::abs(low), std::abs(high)) < limit, "stream is out of step with the real event");
        return std::format("{:+.1f} ms ({:+.1f} .. {:+.1f}, {} events)", sum / std::max(n, 1), low, high, n);
    };
    printf("recorded picture against display clock: %s\n", lateness(flashes, pattern.flashTimes(), 25).c_str());
    printf("recorded sound against audio clock:     %s\n", lateness(beeps, pattern.toneTimes(), 10).c_str());
    printf("video %.3f s, audio %.3f s\n", r.info.duration, a.start + double(a.left.size()) / a.rate);
    expect(nBefore + nAfter >= int(seconds * 0.8), "too few matching events");
    expect(std::abs(before - after) < 15, "the pause or clock drift moved the sound");
    expect(std::abs(r.info.duration - r.totals.seconds) < 0.05, "file duration differs from the recorded time");
    std::error_code ec;
    fs::remove(r.file, ec);
}

// Constant motion on the full display, without a sound; memory has to stay flat after the warm-up.
void testEndurance(double seconds, int fps) {
    const auto display = findDisplay(L"");
    const Rect area{0, 0, 480, 270};
    Pattern pattern(area, false);
    auto c = baseConfig(area);
    c.target.kind = SourceKind::Display;
    c.fps = fps;
    c.audio.system.enabled = true;
    std::vector<double> memory;
    const auto r = record(c, seconds, nullptr, [&](RecordingSession& s) {
        double next = seconds * 0.2;
        while (s.seconds() < seconds) {
            Sleep(50);
            if (s.seconds() < next) continue;
            next += std::max(1.0, seconds / 40);
            const auto st = s.stats();
            memory.push_back(double(st.system.privateBytes) / 1048576);
        }
    });
    const auto p = analysePacing(r.file, display->rect.width, fps);
    double sx = 0, sy = 0, sxy = 0, sxx = 0;
    const double n = double(memory.size());
    for (size_t i = 0; i < memory.size(); ++i) {
        const double x = double(i) * std::max(1.0, seconds / 40) / 60;
        sx += x; sy += memory[i]; sxy += x * memory[i]; sxx += x * x;
    }
    const double slope = (n * sxy - sx * sy) / std::max(n * sxx - sx * sx, 1e-9);
    printf("%.0f s at %d fps: %d frames, %llu dropped, CPU %.1f %%, GPU %.1f %%\n", r.totals.seconds, fps, p.frames, r.totals.droppedFrames,
           r.totals.system.cpuPercent, r.totals.system.gpuPercent);
    printf("private memory %.1f .. %.1f MB, trend %+.2f MB per minute (includes the test pattern's own share)\n",
           *std::min_element(memory.begin(), memory.end()), *std::max_element(memory.begin(), memory.end()), slope);
    expect(r.ok, r.problem.c_str());
    expect(double(r.totals.droppedFrames) < r.totals.seconds * fps * 0.005, "more than 0.5 % dropped");
    expect(memory.back() - memory.front() < 12, "memory keeps growing");
    std::error_code ec;
    fs::remove(r.file, ec);
}

// Volume and mute are changed while a quiet tone plays; the level in the file has to follow.
void testVolume() {
    constexpr int rate = 48000, length = rate * 12;
    std::vector<uint8_t> wav(44 + length * 2);
    const auto put = [&](size_t at, uint32_t v, int bytes) { std::memcpy(wav.data() + at, &v, size_t(bytes)); };
    std::memcpy(wav.data(), "RIFF    WAVEfmt ", 16);
    put(4, uint32_t(wav.size() - 8), 4); put(16, 16, 4); put(20, 1, 2); put(22, 1, 2); put(24, rate, 4); put(28, rate * 2, 4); put(32, 2, 2); put(34, 16, 2);
    std::memcpy(wav.data() + 36, "data", 4);
    put(40, length * 2, 4);
    for (int i = 0; i < length; ++i) {
        const auto s = int16_t(std::lround(1600 * std::sin(6.283185307 * 440 * i / rate)));
        std::memcpy(wav.data() + 44 + i * 2, &s, 2);
    }
    const Rect area{0, 0, 320, 240};
    auto c = baseConfig(area);
    c.audio.system.enabled = true;
    struct Step { const char* name; float gain; bool muted; };
    const Step steps[] = {{"100 %", 1, false}, {"50 %", 0.5f, false}, {"200 %", 2, false}, {"muted", 1, true}, {"100 % again", 1, false}};
    PlaySoundW(reinterpret_cast<LPCWSTR>(wav.data()), nullptr, SND_MEMORY | SND_ASYNC);
    const auto r = record(c, 8, nullptr, [&](RecordingSession& s) {
        for (int i = 0; i < 5; ++i) {
            while (s.seconds() < 0.5 + i * 1.5) Sleep(2);
            s.audio(AudioKind::System)->setGain(steps[i].gain);
            s.audio(AudioKind::System)->setMuted(steps[i].muted);
        }
    });
    PlaySoundW(nullptr, nullptr, 0);
    const auto audio = test::decodeFile(r.file, [](const AVFrame*, double) {}, true);
    expect(audio.size() == 1, "one audio track expected");
    if (audio.empty()) return;
    double reference = 0;
    for (int i = 0; i < 5; ++i) {
        // Strength of the tone alone, in the middle second of each step.
        double re = 0, im = 0;
        const auto from = size_t((0.75 + i * 1.5 - audio[0].start) * audio[0].rate);
        for (int k = 0; k < audio[0].rate; ++k) {
            const double phase = 6.283185307 * 440 * k / audio[0].rate, v = audio[0].left.at(from + size_t(k));
            re += v * std::cos(phase);
            im += v * std::sin(phase);
        }
        const double level = 2 * std::sqrt(re * re + im * im) / audio[0].rate;
        if (i == 0) reference = level;
        const double want = steps[i].muted ? 0 : steps[i].gain;
        printf("%-12s level %.4f, %3.0f %% of the original\n", steps[i].name, level, 100 * level / std::max(reference, 1e-9));
        expect(std::abs(level / std::max(reference, 1e-9) - want) < 0.02, "the recorded level does not follow the volume");
    }
    expect(reference > 0.01, "the tone was not recorded");
    std::error_code ec;
    fs::remove(r.file, ec);
}

// The disk fills up while recording: warn first, then ask for a stop while the file is still intact.
void testLowDisk() {
    const Rect area{0, 0, 640, 360};
    Pattern pattern(area, false);
    const auto c = baseConfig(area);
    std::atomic<int> warnings = 0;
    std::atomic<bool> full = false;
    RecordingResult r;
    {
        RecordingSession s(c, workingEncoders(), nullptr, outputDir() / L"journal", [&](RecordingSession::Event e, const std::string& m) {
            printf("    note: %s\n", m.c_str());
            if (e == RecordingSession::Event::Warning) ++warnings;
            if (e == RecordingSession::Event::DiskFull) full = true;
        });
        while (s.seconds() < 1) Sleep(5);
        freeDiskSpaceTestValue = 1000ll << 20;
        while (s.seconds() < 3) Sleep(5);
        expect(warnings == 1 && !full, "one warning expected while space runs low");
        freeDiskSpaceTestValue = 150ll << 20;
        while (s.seconds() < 6 && !full) Sleep(5);
        expect(full, "no stop was requested on a full disk");
        r = s.stop();
    }
    bool refused = false;
    try {
        RecordingSession s(c, workingEncoders(), nullptr, outputDir() / L"journal", [](RecordingSession::Event, const std::string&) {});
        s.stop();
    } catch (const std::exception& e) {
        printf("    new recording: %s\n", e.what());
        refused = true;
    }
    freeDiskSpaceTestValue = -1;
    expect(refused, "a recording started on a full disk");
    expect(r.ok, r.problem.c_str());
    printf("kept %.1f s, %d x %d\n", r.info.duration, r.info.size.width, r.info.size.height);
    std::error_code ec;
    fs::remove(r.file, ec);
}

}  // namespace

int main(int argc, char** argv) {
    ComScope com;
    _putenv_s("SVT_LOG", "1");
    av_log_set_level(AV_LOG_ERROR);
    const std::string mode = argc > 1 ? argv[1] : "";
    std::vector<int> numbers;
    for (int i = 2; i < argc; ++i) numbers.push_back(atoi(argv[i]));
    try {
        if (mode == "quality") testQuality(argc > 2 ? argv[2] : "");
        else if (mode == "capture") testCapture();
        else if (mode == "window") testWindow();
        else if (mode == "pacing") testPacing(numbers.empty() ? std::vector{30, 60, 120, 144, 240} : numbers);
        else if (mode == "sync") testSync(numbers.empty() ? 20 : numbers[0]);
        else if (mode == "volume") testVolume();
        else if (mode == "lowdisk") testLowDisk();
        else if (mode == "endurance") testEndurance(numbers.empty() ? 60 : numbers[0], numbers.size() > 1 ? numbers[1] : 60);
        else {
            printf("usage: live_tests quality | capture | window | pacing [FPS...] | sync [SECONDS] | volume | lowdisk | endurance [SECONDS] [FPS]\n");
            return 2;
        }
    } catch (const std::exception& e) {
        printf("error: %s\n", e.what());
        return 1;
    }
    printf(g_failures ? "%d check(s) FAILED\n" : "all checks passed\n", g_failures);
    return g_failures ? 1 : 0;
}
