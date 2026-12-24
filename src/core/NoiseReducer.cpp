#include "NoiseReducer.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>
#include <stdexcept>

extern "C" {
#include <libavutil/mem.h>
#include <libavutil/tx.h>
}

namespace pc {
namespace {

constexpr int kOverlap = 4;               // windows covering each sample
constexpr float kFloor = 0.05f;           // -26 dB: what is left of a band that holds only noise
constexpr float kMargin = 1.6f;           // noise fluctuates around its average
constexpr float kPriorSmoothing = 0.97f;  // keeps single bands from flickering ("musical noise")
constexpr float kPresenceRatio = 3.0f;    // power above the recent minimum that counts as speech

}  // namespace

// Short-time spectral filter: noise tracking after Cohen's MCRA (averaging controlled by the
// minimum of the recent past), then a Wiener gain with decision-directed smoothing.
struct NoiseReducer::Impl {
    int size, hop, bins;
    AVTXContext *forward = nullptr, *inverse = nullptr;
    av_tx_fn forwardFn = nullptr, inverseFn = nullptr;
    // Left and right travel as the real and imaginary part of one transform.
    AVComplexFloat *time = nullptr, *spectrum = nullptr;
    std::vector<float> window, input, overlap;
    std::vector<float> power, smooth, minimum, nextMinimum, presence, noise, clean;
    int filled = 0;       // new frames waiting at the end of `input`
    int signalHops = 0;   // hops in a row that were not digital silence
    int frame = 0;        // analysed frames since the noise estimate started
    int minimumSpan;      // frames in half of the minimum search

    explicit Impl(int rate) {
        size = rate > 50000 ? 3072 : 1536;  // 32 ms at 48 kHz
        hop = size / kOverlap;
        bins = size / 2 + 1;
        minimumSpan = std::max(rate / hop * 12 / 10, 1);
        const float scale = 1.0f;
        if (av_tx_init(&forward, &forwardFn, AV_TX_FLOAT_FFT, 0, size, &scale, 0) < 0 ||
            av_tx_init(&inverse, &inverseFn, AV_TX_FLOAT_FFT, 1, size, &scale, 0) < 0)
            throw std::runtime_error("Noise reduction could not be started");
        time = static_cast<AVComplexFloat*>(av_malloc_array(size_t(size), sizeof(AVComplexFloat)));
        spectrum = static_cast<AVComplexFloat*>(av_malloc_array(size_t(size), sizeof(AVComplexFloat)));
        if (!time || !spectrum) throw std::bad_alloc();
        window.resize(size_t(size));
        for (int i = 0; i < size; ++i) window[size_t(i)] = float(std::sin(std::numbers::pi * (i + 0.5) / size));  // root of Hann
        input.assign(size_t(size) * 2, 0.0f);
        overlap.assign(size_t(size) * 2, 0.0f);
        for (auto* v : {&power, &smooth, &minimum, &nextMinimum, &presence, &noise, &clean}) v->assign(size_t(bins), 0.0f);
    }
    ~Impl() {
        av_tx_uninit(&forward);
        av_tx_uninit(&inverse);
        av_free(time);
        av_free(spectrum);
    }

    void trackNoise() {
        const bool first = frame == 0;
        const bool settling = frame < kOverlap * 4;
        // Microphones fade in when they are opened, so the first levels are too low. Forget them soon.
        const bool renew = frame % (frame < minimumSpan / 2 ? std::max(minimumSpan / 6, 1) : minimumSpan) == 0;
        for (int k = 0; k < bins; ++k) {
            const size_t i = size_t(k);
            const float around = 0.25f * power[size_t(std::max(k - 1, 0))] + 0.5f * power[i] + 0.25f * power[size_t(std::min(k + 1, bins - 1))];
            smooth[i] = first ? around : 0.8f * smooth[i] + 0.2f * around;
            if (first) minimum[i] = nextMinimum[i] = smooth[i];
            else if (renew) {
                minimum[i] = std::min(nextMinimum[i], smooth[i]);
                nextMinimum[i] = smooth[i];
            } else {
                minimum[i] = std::min(minimum[i], smooth[i]);
                nextMinimum[i] = std::min(nextMinimum[i], smooth[i]);
            }
            presence[i] = 0.2f * presence[i] + (smooth[i] > kPresenceRatio * minimum[i] ? 0.8f : 0.0f);
            // The first moments decide quickly, everything after that averages over 160 ms of pauses.
            const float keep = settling ? float(frame) / float(frame + 1) : 0.95f + 0.05f * presence[i];
            noise[i] = keep * noise[i] + (1 - keep) * power[i];
        }
        ++frame;
    }

    void filterWindow() {
        for (int i = 0; i < size; ++i) time[i] = {input[size_t(i) * 2] * window[size_t(i)], input[size_t(i) * 2 + 1] * window[size_t(i)]};
        forwardFn(forward, spectrum, time, sizeof(AVComplexFloat));
        const auto energy = [](const AVComplexFloat& c) { return c.re * c.re + c.im * c.im; };
        for (int k = 0; k < bins; ++k) power[size_t(k)] = energy(spectrum[k]) + energy(spectrum[(size - k) % size]);
        // Digital silence, as delivered while a device starts or is switched off, is no noise level.
        if (signalHops >= kOverlap) trackNoise();

        for (int k = 0; k < bins; ++k) {
            const size_t i = size_t(k);
            const float floorPower = std::max(noise[i] * kMargin, 1e-12f);
            const float now = std::max(power[i] / floorPower - 1, 0.0f);
            const float prior = kPriorSmoothing * clean[i] / floorPower + (1 - kPriorSmoothing) * now;
            float gain = std::max(prior / (1 + prior), kFloor);
            clean[i] = gain * gain * power[i];
            if (k == 0) gain = 0;  // constant offset
            // The same real gain on both mirrored bins filters left and right alike.
            spectrum[k].re *= gain;
            spectrum[k].im *= gain;
            if (k > 0 && k < size - k) {
                spectrum[size - k].re *= gain;
                spectrum[size - k].im *= gain;
            }
        }
        inverseFn(inverse, time, spectrum, sizeof(AVComplexFloat));
        const float scale = 2.0f / float(kOverlap) / float(size);
        for (int i = 0; i < size; ++i) {
            overlap[size_t(i) * 2] += time[i].re * window[size_t(i)] * scale;
            overlap[size_t(i) * 2 + 1] += time[i].im * window[size_t(i)] * scale;
        }
    }
};

NoiseReducer::NoiseReducer(int sampleRate) : impl_(std::make_unique<Impl>(sampleRate)) {}
NoiseReducer::~NoiseReducer() = default;

int NoiseReducer::delayFrames() const { return impl_->size - impl_->hop; }

void NoiseReducer::process(const float* data, int frames, std::vector<float>& out) {
    auto& m = *impl_;
    const size_t step = size_t(m.hop) * 2, all = size_t(m.size) * 2;
    while (frames > 0) {
        const int n = std::min(frames, m.hop - m.filled);
        std::copy_n(data, size_t(n) * 2, m.input.data() + all - step + size_t(m.filled) * 2);
        m.filled += n;
        data += size_t(n) * 2;
        frames -= n;
        if (m.filled < m.hop) break;
        m.filled = 0;
        const bool silent = std::all_of(m.input.end() - ptrdiff_t(step), m.input.end(), [](float s) { return s == 0; });
        m.signalHops = silent ? 0 : m.signalHops + 1;
        m.filterWindow();
        out.insert(out.end(), m.overlap.begin(), m.overlap.begin() + ptrdiff_t(step));
        std::copy(m.overlap.begin() + ptrdiff_t(step), m.overlap.end(), m.overlap.begin());
        std::fill(m.overlap.end() - ptrdiff_t(step), m.overlap.end(), 0.0f);
        std::copy(m.input.begin() + ptrdiff_t(step), m.input.end(), m.input.begin());
    }
}

}  // namespace pc
