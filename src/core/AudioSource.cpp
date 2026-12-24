#include "AudioSource.h"

#include <mmdeviceapi.h>
#include <audioclient.h>
#include <endpointvolume.h>
#include <propsys.h>
#include <functiondiscoverykeys_devpkey.h>

#include <algorithm>
#include <cmath>

extern "C" {
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavutil/channel_layout.h>
#include <libavutil/frame.h>
#include <libswresample/swresample.h>
}

namespace pc {
namespace {

ComPtr<IMMDeviceEnumerator> deviceEnumerator() {
    ComPtr<IMMDeviceEnumerator> e;
    checkHr(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&e)), "Audio devices");
    return e;
}

std::wstring deviceIdOf(IMMDevice* device) {
    wchar_t* id = nullptr;
    std::wstring out;
    if (device && SUCCEEDED(device->GetId(&id))) out = id;
    CoTaskMemFree(id);
    return out;
}

EDataFlow flowOf(AudioKind kind) { return kind == AudioKind::System ? eRender : eCapture; }

std::wstring defaultDeviceId(AudioKind kind) {
    ComPtr<IMMDevice> device;
    try {
        deviceEnumerator()->GetDefaultAudioEndpoint(flowOf(kind), eConsole, &device);
    } catch (const std::exception&) {
    }
    return deviceIdOf(device.Get());
}

struct SwrDeleter {
    void operator()(SwrContext* s) const { swr_free(&s); }
};

const char* kindName(AudioKind kind) { return kind == AudioKind::System ? "System audio" : "Microphone"; }

}  // namespace

std::wstring otherPlayingOutput(const std::wstring& recordedId) {
    try {
        ComScope com;
        const auto enumerator = deviceEnumerator();
        const auto recorded = recordedId.empty() ? defaultDeviceId(AudioKind::System) : recordedId;
        for (const auto& d : listAudioDevices(AudioKind::System)) {
            if (d.id == recorded) continue;
            ComPtr<IMMDevice> device;
            ComPtr<IAudioMeterInformation> meter;
            float peak = 0;
            if (SUCCEEDED(enumerator->GetDevice(d.id.c_str(), &device)) &&
                SUCCEEDED(device->Activate(__uuidof(IAudioMeterInformation), CLSCTX_ALL, nullptr, &meter)) &&
                SUCCEEDED(meter->GetPeakValue(&peak)) && peak > 0.003f)
                return d.name;
        }
    } catch (const std::exception&) {
    }
    return {};
}

std::vector<AudioDevice> listAudioDevices(AudioKind kind) {
    std::vector<AudioDevice> list;
    try {
        ComScope com;
        const auto enumerator = deviceEnumerator();
        const auto defaultId = defaultDeviceId(kind);
        ComPtr<IMMDeviceCollection> collection;
        checkHr(enumerator->EnumAudioEndpoints(flowOf(kind), DEVICE_STATE_ACTIVE, &collection), "Audio devices");
        UINT count = 0;
        collection->GetCount(&count);
        for (UINT i = 0; i < count; ++i) {
            ComPtr<IMMDevice> device;
            ComPtr<IPropertyStore> props;
            if (FAILED(collection->Item(i, &device)) || FAILED(device->OpenPropertyStore(STGM_READ, &props))) continue;
            AudioDevice d;
            d.id = deviceIdOf(device.Get());
            PROPVARIANT name;
            PropVariantInit(&name);
            if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &name)) && name.vt == VT_LPWSTR) d.name = name.pwszVal;
            PropVariantClear(&name);
            d.isDefault = d.id == defaultId;
            list.push_back(std::move(d));
        }
    } catch (const std::exception& e) {
        logWarn("Audio device enumeration failed: {}", e.what());
    }
    return list;
}

// ---------------------------------------------------------------- noise reduction

struct NoiseReducer::Impl {
    AVFilterGraph* graph = nullptr;
    AVFilterContext* source = nullptr;
    AVFilterContext* sink = nullptr;
    AVFrame* frame = av_frame_alloc();
    int rate;
    int64_t pts = 0;
    ~Impl() {
        avfilter_graph_free(&graph);
        av_frame_free(&frame);
    }
};

NoiseReducer::NoiseReducer(int sampleRate) : impl_(std::make_unique<Impl>()) {
    impl_->rate = sampleRate;
    impl_->graph = avfilter_graph_alloc();
    impl_->graph->nb_threads = 1;
    const auto args = std::format("time_base=1/{0}:sample_rate={0}:sample_fmt=flt:channel_layout=stereo", sampleRate);
    checkAv(avfilter_graph_create_filter(&impl_->source, avfilter_get_by_name("abuffer"), "in", args.c_str(), nullptr, impl_->graph), "Audio filter input");
    checkAv(avfilter_graph_create_filter(&impl_->sink, avfilter_get_by_name("abuffersink"), "out", nullptr, nullptr, impl_->graph), "Audio filter output");
    AVFilterInOut* inputs = avfilter_inout_alloc();
    AVFilterInOut* outputs = avfilter_inout_alloc();
    outputs->name = av_strdup("in");
    outputs->filter_ctx = impl_->source;
    outputs->pad_idx = 0;
    outputs->next = nullptr;
    inputs->name = av_strdup("out");
    inputs->filter_ctx = impl_->sink;
    inputs->pad_idx = 0;
    inputs->next = nullptr;
    // Rumble filter, then spectral subtraction. The fixed -40 dB floor removes far more hiss than
    // the tracking mode of the filter, which takes steady noise for signal.
    const int err = avfilter_graph_parse_ptr(
        impl_->graph, "highpass=f=70,afftdn=nr=18:nf=-40,aformat=sample_fmts=flt:channel_layouts=stereo", &inputs, &outputs, nullptr);
    avfilter_inout_free(&inputs);
    avfilter_inout_free(&outputs);
    checkAv(err, "Noise reduction filter");
    checkAv(avfilter_graph_config(impl_->graph, nullptr), "Noise reduction filter");
    // afftdn overlaps three windows, so its output trails the input by two hops of rate / 80.
    delay_ = 2 * (sampleRate / 80);
}

NoiseReducer::~NoiseReducer() = default;

void NoiseReducer::process(const float* data, int frames, std::vector<float>& out) {
    AVFrame* f = impl_->frame;
    f->format = AV_SAMPLE_FMT_FLT;
    f->sample_rate = impl_->rate;
    f->nb_samples = frames;
    f->pts = impl_->pts;
    av_channel_layout_default(&f->ch_layout, 2);
    impl_->pts += frames;
    checkAv(av_frame_get_buffer(f, 0), "Audio buffer");
    std::copy_n(data, size_t(frames) * 2, reinterpret_cast<float*>(f->data[0]));
    checkAv(av_buffersrc_add_frame(impl_->source, f), "Noise reduction");
    av_frame_unref(f);
    while (av_buffersink_get_frame(impl_->sink, f) >= 0) {
        const auto* samples = reinterpret_cast<const float*>(f->data[0]);
        out.insert(out.end(), samples, samples + size_t(f->nb_samples) * 2);
        av_frame_unref(f);
    }
}

// ---------------------------------------------------------------- capture

AudioSource::AudioSource(AudioKind kind, const AudioInputConfig& config, int sampleRate, bool noiseReduction,
                         const SessionClock* clock, Notify onProblem)
    : kind_(kind), deviceId_(config.deviceId), rate_(sampleRate), clock_(clock), notify_(std::move(onProblem)),
      timeline_(sampleRate, clock ? 8.0 : 0.05), gain_(config.gain), muted_(config.muted) {
    if (noiseReduction) noise_ = std::make_unique<NoiseReducer>(sampleRate);
    currentGain_ = config.muted ? 0.0f : config.gain;
    stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    thread_ = std::thread([this] { run(); });
}

AudioSource::~AudioSource() {
    SetEvent(stop_);
    thread_.join();
    CloseHandle(stop_);
}

void AudioSource::run() {
    nameThread(kind_ == AudioKind::System ? L"PixelCapture system audio" : L"PixelCapture microphone");
    ComScope com;
    MmcssScope priority(L"Audio");
    bool reported = false;
    while (WaitForSingleObject(stop_, 0) != WAIT_OBJECT_0) {
        try {
            captureOnce(defaultDeviceId(kind_));
            reported = false;
        } catch (const std::exception& e) {
            delivering_ = false;
            if (!reported) {
                logWarn("{}: {}", kindName(kind_), e.what());
                if (notify_) notify_(std::format("{} is unavailable. PixelCapture keeps trying to reconnect. ({})", kindName(kind_), e.what()));
            }
            reported = true;
            if (WaitForSingleObject(stop_, 1000) == WAIT_OBJECT_0) return;
        }
    }
}

// Runs until stopped, until the default device changes, or until the device fails (throws).
void AudioSource::captureOnce(const std::wstring& openedDefault) {
    const auto enumerator = deviceEnumerator();
    ComPtr<IMMDevice> device;
    const bool followDefault = deviceId_.empty();
    if (followDefault)
        checkHr(enumerator->GetDefaultAudioEndpoint(flowOf(kind_), eConsole, &device), "No audio device");
    else
        checkHr(enumerator->GetDevice(deviceId_.c_str(), &device), "Audio device not found");
    ComPtr<IAudioClient> client;
    checkHr(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client), "Audio device");
    WAVEFORMATEX* mix = nullptr;
    checkHr(client->GetMixFormat(&mix), "Audio format");
    std::unique_ptr<WAVEFORMATEX, decltype(&CoTaskMemFree)> mixGuard(mix, CoTaskMemFree);
    const DWORD flags = kind_ == AudioKind::System ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0;
    checkHr(client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 200 * kTicksPerMs, 0, mix, nullptr), "Audio stream");
    ComPtr<IAudioCaptureClient> capture;
    checkHr(client->GetService(IID_PPV_ARGS(&capture)), "Audio capture");

    // Shared mode always mixes in 32-bit float, but the format tag is checked rather than assumed.
    AVSampleFormat inputFormat = AV_SAMPLE_FMT_NONE;
    WORD tag = mix->wFormatTag;
    if (tag == WAVE_FORMAT_EXTENSIBLE) tag = WORD(reinterpret_cast<WAVEFORMATEXTENSIBLE*>(mix)->SubFormat.Data1);
    if (tag == WAVE_FORMAT_IEEE_FLOAT && mix->wBitsPerSample == 32) inputFormat = AV_SAMPLE_FMT_FLT;
    else if (tag == WAVE_FORMAT_PCM && mix->wBitsPerSample == 16) inputFormat = AV_SAMPLE_FMT_S16;
    else if (tag == WAVE_FORMAT_PCM && mix->wBitsPerSample == 32) inputFormat = AV_SAMPLE_FMT_S32;
    else throw Error("Unsupported device sample format");

    const int inputRate = int(mix->nSamplesPerSec), channels = mix->nChannels;
    AVChannelLayout inLayout{}, outLayout = AV_CHANNEL_LAYOUT_STEREO;
    av_channel_layout_default(&inLayout, channels);
    SwrContext* raw = nullptr;
    checkAv(swr_alloc_set_opts2(&raw, &outLayout, AV_SAMPLE_FMT_FLT, rate_, &inLayout, inputFormat, inputRate, 0, nullptr), "Resampler");
    std::unique_ptr<SwrContext, SwrDeleter> swr(raw);
    if (channels == 1) {
        const double both[] = {1.0, 1.0};  // full level on both sides instead of the default -3 dB
        swr_set_matrix(swr.get(), both, 1);
    }
    checkAv(swr_init(swr.get()), "Resampler");

    checkHr(client->Start(), "Audio start");
    logInfo("{} opened: {} Hz, {} channels", kindName(kind_), inputRate, channels);
    std::vector<float> converted;
    std::vector<uint8_t> silence;
    Ticks nextDefaultCheck = nowTicks() + kTicksPerSecond;
    Ticks nextDriftCheck = nowTicks() + 4 * kTicksPerSecond;

    while (WaitForSingleObject(stop_, 10) != WAIT_OBJECT_0) {
        UINT32 packet = 0;
        checkHr(capture->GetNextPacketSize(&packet), "Audio device lost");
        while (packet) {
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD state = 0;
            UINT64 position = 0, timestamp = 0;
            checkHr(capture->GetBuffer(&data, &frames, &state, &position, &timestamp), "Audio device lost");
            if (state & AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY) ++glitches_;
            if (state & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR || !timestamp)
                timestamp = UINT64(nowTicks() - int64_t(frames) * kTicksPerSecond / inputRate);
            if (state & AUDCLNT_BUFFERFLAGS_SILENT) {
                silence.assign(size_t(frames) * mix->nBlockAlign, 0);
                data = silence.data();
            }
            const int capacity = int(swr_get_out_samples(swr.get(), int(frames)));
            converted.resize(size_t(std::max(capacity, 0)) * 2);
            // Samples still inside the resampler come out first, so the block starts that much earlier.
            const int64_t delayed = swr_get_delay(swr.get(), rate_);
            uint8_t* out[] = {reinterpret_cast<uint8_t*>(converted.data())};
            const uint8_t* in[] = {data};
            const int produced = swr_convert(swr.get(), out, capacity, in, int(frames));
            capture->ReleaseBuffer(frames);
            checkAv(produced, "Resampler");
            delivering_ = true;
            if (clock_) {
                const Ticks at = Ticks(timestamp);
                if (!clock_->excluded(at)) {
                    const int64_t index = clock_->mediaTime(at) * rate_ / kTicksPerSecond - delayed;
                    process(converted.data(), produced, index);
                }
            } else {
                process(converted.data(), produced, 0);
            }
            checkHr(capture->GetNextPacketSize(&packet), "Audio device lost");
        }

        const Ticks now = nowTicks();
        if (clock_ && now >= nextDriftCheck) {
            // The sound card and the performance counter run on different crystals. Stretch the
            // audio by a few samples per second, far below audibility, to stay locked to the video.
            const double drift = timeline_.drift();
            const int correction = std::abs(drift) < rate_ * 0.001 ? 0 : int(std::clamp(drift / 2, -rate_ * 0.002, rate_ * 0.002));
            swr_set_compensation(swr.get(), correction, rate_);
            nextDriftCheck = now + kTicksPerSecond;
        }
        if (followDefault && now >= nextDefaultCheck) {
            nextDefaultCheck = now + kTicksPerSecond;
            if (defaultDeviceId(kind_) != openedDefault) {
                logInfo("{}: the default device changed", kindName(kind_));
                break;
            }
        }
    }
    client->Stop();
}

void AudioSource::process(const float* data, int frames, int64_t index) {
    if (frames <= 0) return;
    work_.clear();
    if (noise_) {
        noise_->process(data, frames, work_);
        // The filter works in whole hops: its output starts with input held back from earlier blocks.
        const int produced = int(work_.size() / 2);
        index -= noiseHeld_ + noise_->delayFrames();
        noiseHeld_ += frames - produced;
        frames = produced;
        if (frames == 0) return;
    } else {
        work_.assign(data, data + size_t(frames) * 2);
    }
    const float target = muted_ ? 0.0f : gain_.load();
    const float step = (target - currentGain_) / float(frames);
    float peak = 0, raw = 0;
    for (int i = 0; i < frames; ++i) {
        currentGain_ += step;
        for (int c = 0; c < 2; ++c) {
            float& s = work_[size_t(i) * 2 + c];
            raw = std::max(raw, std::abs(s));
            s *= currentGain_;
            peak = std::max(peak, std::abs(s));
        }
    }
    currentGain_ = target;
    if (raw > 0.0005f) heard_ = true;  // -66 dB
    float seen = peak_;
    while (peak > seen && !peak_.compare_exchange_weak(seen, peak)) {
    }
    if (clock_) timeline_.write(index, work_.data(), frames);
}

}  // namespace pc
