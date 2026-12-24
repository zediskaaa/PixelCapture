#include "CameraPicture.h"

#include <algorithm>
#include <cmath>

namespace pc::camera {
namespace {

int rgbStride(int width) { return (width * 3 + 3) & ~3; }

// Source pixels covered by each target pixel, with weights that add up to 4096.
struct Coverage {
    std::vector<int> first, start;
    std::vector<uint16_t> weights;
    Coverage(int source, int target) : first(size_t(target)), start(size_t(target) + 1) {
        const double scale = double(source) / target;
        for (int i = 0; i < target; ++i) {
            // Enlarging blends the two nearest pixels, reducing averages everything in between.
            const double width = std::max(scale, 1.0), centre = (i + 0.5) * scale;
            const double from = std::max(centre - width / 2, 0.0), to = std::min(centre + width / 2, double(source));
            const int a = int(from), b = std::min(int(std::ceil(to)), source);
            first[size_t(i)] = a;
            start[size_t(i)] = int(weights.size());
            int sum = 0;
            for (int k = a; k < b; ++k) {
                const double part = std::min(to, k + 1.0) - std::max(from, double(k));
                const int w = int(std::lround(part / (to - from) * 4096));
                weights.push_back(uint16_t(w));
                sum += w;
            }
            auto& largest = *std::max_element(weights.begin() + start[size_t(i)], weights.end());
            largest = uint16_t(largest + 4096 - sum);
        }
        start[size_t(target)] = int(weights.size());
    }
};

uint8_t clampByte(int v) { return uint8_t(std::clamp(v, 0, 255)); }

}  // namespace

size_t imageBytes(const Format& f) {
    switch (f.layout) {
        case Layout::Yuy2: return size_t(f.width) * f.height * 2;
        case Layout::Rgb24: return size_t(rgbStride(f.width)) * f.height;
        default: return size_t(f.width) * f.height * 3 / 2;
    }
}

void resample(const uint8_t* source, int sw, int sh, uint8_t* target, int tw, int th, int stride, int channels) {
    if (sw == tw && sh == th) {
        for (int y = 0; y < th; ++y) std::memcpy(target + size_t(y) * stride, source + size_t(y) * sw * channels, size_t(tw) * channels);
        return;
    }
    const Coverage columns(sw, tw), rows(sh, th);
    const int values = tw * channels;
    // Rows are reduced horizontally once and kept while the target rows still need them.
    const int depth = sh / th + 3;
    std::vector<uint16_t> lines(size_t(values) * depth);
    std::vector<int> held(size_t(depth), -1);
    std::vector<uint32_t> sum(static_cast<size_t>(values));
    for (int y = 0; y < th; ++y) {
        std::fill(sum.begin(), sum.end(), 1u << 19);
        const int from = rows.first[size_t(y)];
        for (int n = rows.start[size_t(y)]; n < rows.start[size_t(y) + 1]; ++n) {
            const int row = from + n - rows.start[size_t(y)];
            uint16_t* line = lines.data() + size_t(row % depth) * values;
            if (held[size_t(row % depth)] != row) {
                held[size_t(row % depth)] = row;
                const uint8_t* in = source + size_t(row) * sw * channels;
                for (int x = 0; x < tw; ++x) {
                    const int a = columns.start[size_t(x)], b = columns.start[size_t(x) + 1];
                    const uint8_t* p = in + size_t(columns.first[size_t(x)]) * channels;
                    for (int c = 0; c < channels; ++c) {
                        uint32_t v = 8;
                        for (int k = a; k < b; ++k) v += uint32_t(p[(k - a) * channels + c]) * columns.weights[size_t(k)];
                        line[x * channels + c] = uint16_t(v >> 4);  // 8 bits plus 8 bits of fraction
                    }
                }
            }
            const uint32_t w = rows.weights[size_t(n)];
            for (int i = 0; i < values; ++i) sum[size_t(i)] += line[i] * w;
        }
        uint8_t* out = target + size_t(y) * stride;
        for (int i = 0; i < values; ++i) out[i] = uint8_t(std::min(sum[size_t(i)] >> 20, 255u));
    }
}

void convertToBt601(uint8_t* luma, uint8_t* chroma, int width, int height) {
    constexpr int half = 1 << 15;
    for (int y = 0; y < height; y += 2) {
        uint8_t* rows[] = {luma + size_t(y) * width, luma + size_t(y + 1) * width};
        uint8_t* c = chroma + size_t(y / 2) * width;
        for (int x = 0; x < width; x += 2) {
            const int u = c[x] - 128, v = c[x + 1] - 128;
            const int add = (6508 * u + 12563 * v + half) >> 16;
            for (uint8_t* row : rows) {
                row[x] = clampByte(row[x] + add);
                row[x + 1] = clampByte(row[x + 1] + add);
            }
            c[x] = clampByte(128 + ((64871 * u - 7252 * v + half) >> 16));
            c[x + 1] = clampByte(128 + ((-4748 * u + 64448 * v + half) >> 16));
        }
    }
}

PictureReader::~PictureReader() { disconnect(); }

void PictureReader::disconnect() {
    if (header_) UnmapViewOfFile(header_);
    if (mapping_) CloseHandle(mapping_);
    header_ = nullptr;
    mapping_ = nullptr;
}

bool PictureReader::connect() {
    if (header_) return true;
    const uint64_t now = GetTickCount64();
    if (now < nextAttempt_) return false;
    nextAttempt_ = now + 250;
    mapping_ = OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, kShareName);
    if (!mapping_) return false;
    header_ = static_cast<Header*>(MapViewOfFile(mapping_, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, kShareBytes));
    if (!header_) disconnect();
    return header_ != nullptr;
}

bool PictureReader::fetch() {
    const uint32_t count = header_->pictures.load(std::memory_order_acquire);
    if (count == 0) return haveShared_ = false;
    if (haveShared_ && count == pictures_) return true;
    shared_.resize(kPictureBytes);
    for (int attempt = 0; attempt < 4; ++attempt) {
        const unsigned s = header_->latest.load(std::memory_order_acquire) % kSlots;
        const uint32_t before = header_->sequence[s].load(std::memory_order_acquire);
        if (before & 1) continue;
        std::memcpy(shared_.data(), slot(header_, s), kPictureBytes);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (header_->sequence[s].load(std::memory_order_relaxed) != before) continue;
        pictures_ = count;
        haveShared_ = true;
        preparedValid_ = false;
        return true;
    }
    return haveShared_;
}

void PictureReader::read(const Format& f, bool fast, uint8_t* target) {
    bool live = false;
    if (connect()) {
        const uint64_t now = GetTickCount64();
        (fast ? header_->reader60Beat : header_->reader30Beat).store(now, std::memory_order_relaxed);
        const uint64_t beat = header_->writerBeat.load(std::memory_order_acquire);
        live = beat && now - std::min(beat, now) < kWriterTimeoutMs && fetch();
        // A restarted PixelCapture reuses the same memory while it is open here, so stay connected.
    }

    const int w = f.width, h = f.height;
    if (!preparedValid_ || !(prepared_ == f) || preparedNotice_ != !live) {
        planes_.resize(size_t(w) * h * 3 / 2);
        if (live) {
            // The whole picture stays visible; other proportions get black bars.
            int pw = w, ph = int(std::lround(double(w) * kHeight / kWidth)) & ~1;
            if (ph > h) {
                ph = h;
                pw = int(std::lround(double(h) * kWidth / kHeight)) & ~1;
            }
            const int x = ((w - pw) / 2) & ~1, y = ((h - ph) / 2) & ~1;
            uint8_t* luma = planes_.data();
            uint8_t* chroma = luma + size_t(w) * h;
            if (pw != w || ph != h) {
                std::memset(luma, 16, size_t(w) * h);
                std::memset(chroma, 128, size_t(w) * h / 2);
            }
            resample(shared_.data(), kWidth, kHeight, luma + size_t(y) * w + x, pw, ph, w, 1);
            resample(shared_.data() + kLumaBytes, kWidth / 2, kHeight / 2, chroma + size_t(y / 2) * w + x, pw / 2, ph / 2, w, 2);
            // No camera interface says which matrix was used. Browsers and most programs guess by size.
            if (h < kHeight && f.layout != Layout::Rgb24) convertToBt601(luma, chroma, w, h);
        } else {
            drawNotice(f);
        }
        prepared_ = f;
        preparedNotice_ = !live;
        preparedValid_ = true;
    }

    const uint8_t* luma = planes_.data();
    const uint8_t* chroma = luma + size_t(w) * h;
    switch (f.layout) {
        case Layout::Nv12: std::memcpy(target, planes_.data(), planes_.size()); break;
        case Layout::I420: {
            std::memcpy(target, luma, size_t(w) * h);
            uint8_t* u = target + size_t(w) * h;
            uint8_t* v = u + size_t(w) * h / 4;
            for (size_t i = 0; i < size_t(w) * h / 4; ++i) {
                u[i] = chroma[i * 2];
                v[i] = chroma[i * 2 + 1];
            }
            break;
        }
        case Layout::Yuy2:
            for (int y = 0; y < h; ++y) {
                const uint8_t* l = luma + size_t(y) * w;
                const uint8_t* c = chroma + size_t(y / 2) * w;
                uint8_t* out = target + size_t(y) * w * 2;
                for (int x = 0; x < w; x += 2, out += 4) {
                    out[0] = l[x];
                    out[1] = c[x];
                    out[2] = l[x + 1];
                    out[3] = c[x + 1];
                }
            }
            break;
        case Layout::Rgb24:
            for (int y = 0; y < h; ++y) {
                const uint8_t* l = luma + size_t(y) * w;
                const uint8_t* c = chroma + size_t(y / 2) * w;
                uint8_t* out = target + size_t(f.topDown ? y : h - 1 - y) * rgbStride(w);
                for (int x = 0; x < w; ++x, out += 3) {
                    const int yy = (l[x] - 16) * 76309 + 32768, u = c[x & ~1] - 128, v = c[x | 1] - 128;
                    out[0] = clampByte((yy + 138438 * u) >> 16);
                    out[1] = clampByte((yy - 13975 * u - 34925 * v) >> 16);
                    out[2] = clampByte((yy + 117489 * v) >> 16);
                }
            }
            break;
    }
}

void PictureReader::drawNotice(const Format& f) {
    const int w = f.width, h = f.height;
    std::memset(planes_.data(), 28, size_t(w) * h);
    std::memset(planes_.data() + size_t(w) * h, 128, size_t(w) * h / 2);
    // Text is drawn by GDI as grey levels. Without GDI the plain dark picture remains.
    BITMAPINFO info{};
    info.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    void* bits = nullptr;
    const HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return;
    if (const HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0)) {
        const HGDIOBJ oldBitmap = SelectObject(dc, bitmap);
        SetBkMode(dc, TRANSPARENT);
        const auto line = [&](const wchar_t* text, int size, int top, COLORREF color) {
            const HFONT font = CreateFontW(-size, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
            const HGDIOBJ old = SelectObject(dc, font);
            SetTextColor(dc, color);
            RECT r{0, top, w, top + size * 2};
            DrawTextW(dc, text, -1, &r, DT_CENTER | DT_SINGLELINE | DT_NOPREFIX);
            DeleteObject(SelectObject(dc, old));
        };
        const int unit = std::max(std::min(h / 18, w / 32), 8);
        line(L"PixelCapture camera has no picture", unit, h / 2 - unit * 3 / 2, RGB(225, 225, 225));
        line(L"Turn on the virtual camera in PixelCapture", unit * 2 / 3, h / 2 + unit / 4, RGB(150, 150, 150));
        GdiFlush();
        const auto* pixels = static_cast<const uint8_t*>(bits);
        for (size_t i = 0; i < size_t(w) * h; ++i) planes_[i] = uint8_t(std::max<int>(28, 16 + pixels[i * 4 + 1] * 219 / 255));
        SelectObject(dc, oldBitmap);
        DeleteObject(bitmap);
    }
    DeleteDC(dc);
}

}  // namespace pc::camera
