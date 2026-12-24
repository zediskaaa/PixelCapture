// DirectShow source filter that appears as "PixelCapture Virtual Camera". Browsers, meeting and chat
// programs load this DLL into their own process, so it depends on nothing but Windows itself.

#include "CameraPicture.h"

#include <initguid.h>
#include <dshow.h>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <new>
#include <thread>

using namespace pc::camera;

namespace {

// Not in the headers of current Windows SDKs.
constexpr GUID kPinProperties = {0x9b00f101, 0x1567, 0x11d1, {0xb3, 0xf1, 0x00, 0xaa, 0x00, 0x37, 0x61, 0xc5}};
constexpr DWORD kPinCategory = 0;
constexpr GUID kAny = {};
constexpr GUID kNv12 = {0x3231564E, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
constexpr GUID kI420 = {0x30323449, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};

constexpr REFERENCE_TIME kSecond = 10'000'000;
constexpr REFERENCE_TIME kShortest = kSecond / 60, kLongest = kSecond / 5;

std::atomic<long> g_objects = 0;
std::atomic<long> g_locks = 0;

struct Mode {
    Format format;
    REFERENCE_TIME interval = kSecond / 30;
    bool operator==(const Mode&) const = default;
};

const std::vector<Mode>& modes() {
    static const std::vector<Mode> list = [] {
        std::vector<Mode> l;
        constexpr int sizes[][2] = {{1920, 1080}, {1280, 720}, {960, 540}, {640, 360}, {640, 480}};
        for (const Layout layout : {Layout::Nv12, Layout::Yuy2, Layout::I420, Layout::Rgb24})
            for (const auto& s : sizes)
                for (const int fps : {30, 60}) l.push_back({{layout, s[0], s[1]}, kSecond / fps});
        return l;
    }();
    return list;
}

void clearType(AM_MEDIA_TYPE& t) {
    CoTaskMemFree(t.pbFormat);
    if (t.pUnk) t.pUnk->Release();
    t = {};
}

HRESULT fillType(const Mode& m, AM_MEDIA_TYPE& t) {
    t = {};
    auto* v = static_cast<VIDEOINFOHEADER*>(CoTaskMemAlloc(sizeof(VIDEOINFOHEADER)));
    if (!v) return E_OUTOFMEMORY;
    *v = {};
    const auto bytes = DWORD(imageBytes(m.format));
    auto& b = v->bmiHeader;
    b.biSize = sizeof(BITMAPINFOHEADER);
    b.biWidth = m.format.width;
    b.biHeight = m.format.topDown ? -m.format.height : m.format.height;
    b.biPlanes = 1;
    b.biSizeImage = bytes;
    switch (m.format.layout) {
        case Layout::Nv12: t.subtype = kNv12; b.biBitCount = 12; break;
        case Layout::I420: t.subtype = kI420; b.biBitCount = 12; break;
        case Layout::Yuy2: t.subtype = MEDIASUBTYPE_YUY2; b.biBitCount = 16; break;
        case Layout::Rgb24: t.subtype = MEDIASUBTYPE_RGB24; b.biBitCount = 24; break;
    }
    b.biCompression = m.format.layout == Layout::Rgb24 ? BI_RGB : t.subtype.Data1;
    SetRect(&v->rcSource, 0, 0, m.format.width, m.format.height);
    v->rcTarget = v->rcSource;
    v->AvgTimePerFrame = m.interval;
    v->dwBitRate = DWORD(std::min<uint64_t>(uint64_t(bytes) * 8 * uint64_t(kSecond) / uint64_t(m.interval), MAXDWORD));
    t.majortype = MEDIATYPE_Video;
    t.bFixedSizeSamples = TRUE;
    t.bTemporalCompression = FALSE;
    t.lSampleSize = bytes;
    t.formattype = FORMAT_VideoInfo;
    t.cbFormat = sizeof(VIDEOINFOHEADER);
    t.pbFormat = reinterpret_cast<BYTE*>(v);
    return S_OK;
}

HRESULT newType(const Mode& m, AM_MEDIA_TYPE** out) {
    auto* t = static_cast<AM_MEDIA_TYPE*>(CoTaskMemAlloc(sizeof(AM_MEDIA_TYPE)));
    if (!t) return E_OUTOFMEMORY;
    const HRESULT hr = fillType(m, *t);
    if (FAILED(hr)) {
        CoTaskMemFree(t);
        return hr;
    }
    *out = t;
    return S_OK;
}

// Any reasonable size is accepted, not only the listed ones.
bool parseType(const AM_MEDIA_TYPE& t, Mode& m) {
    if (t.majortype != MEDIATYPE_Video || t.formattype != FORMAT_VideoInfo || t.cbFormat < sizeof(VIDEOINFOHEADER) || !t.pbFormat) return false;
    if (t.subtype == kNv12) m.format.layout = Layout::Nv12;
    else if (t.subtype == kI420) m.format.layout = Layout::I420;
    else if (t.subtype == MEDIASUBTYPE_YUY2) m.format.layout = Layout::Yuy2;
    else if (t.subtype == MEDIASUBTYPE_RGB24) m.format.layout = Layout::Rgb24;
    else return false;
    const auto& v = *reinterpret_cast<const VIDEOINFOHEADER*>(t.pbFormat);
    const LONG w = v.bmiHeader.biWidth, h = v.bmiHeader.biHeight;
    if (w < 160 || w > kWidth || w % 4 || h < -kHeight || h > kHeight || h % 4 || (h > -120 && h < 120)) return false;
    m.format.width = int(w);
    m.format.height = int(h < 0 ? -h : h);
    m.format.topDown = m.format.layout == Layout::Rgb24 && h < 0;
    m.interval = v.AvgTimePerFrame > 0 ? std::clamp(v.AvgTimePerFrame, kShortest, kLongest) : kSecond / 30;
    return true;
}

// Whether a possibly incomplete type from another filter allows `m`.
bool allows(const AM_MEDIA_TYPE& wanted, const AM_MEDIA_TYPE& t) {
    if (wanted.majortype != kAny && wanted.majortype != t.majortype) return false;
    if (wanted.subtype != kAny && wanted.subtype != t.subtype) return false;
    if (wanted.formattype != kAny && wanted.formattype != t.formattype) return false;
    return true;
}

class Filter;

class TypeList final : public IEnumMediaTypes {
public:
    TypeList(std::vector<Mode> list, size_t at) : list_(std::move(list)), at_(at) { ++g_objects; }
    STDMETHODIMP QueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        *out = id == IID_IUnknown || id == IID_IEnumMediaTypes ? this : nullptr;
        if (!*out) return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ULONG(++references_); }
    STDMETHODIMP_(ULONG) Release() override {
        const long n = --references_;
        if (!n) delete this;
        return ULONG(n);
    }
    STDMETHODIMP Next(ULONG count, AM_MEDIA_TYPE** out, ULONG* fetched) override {
        if (!out || (count != 1 && !fetched)) return E_POINTER;
        ULONG n = 0;
        for (; n < count && at_ < list_.size(); ++n, ++at_)
            if (FAILED(newType(list_[at_], &out[n]))) break;
        if (fetched) *fetched = n;
        return n == count ? S_OK : S_FALSE;
    }
    STDMETHODIMP Skip(ULONG count) override {
        at_ = std::min<size_t>(at_ + count, list_.size());
        return at_ < list_.size() ? S_OK : S_FALSE;
    }
    STDMETHODIMP Reset() override {
        at_ = 0;
        return S_OK;
    }
    STDMETHODIMP Clone(IEnumMediaTypes** out) override {
        if (!out) return E_POINTER;
        *out = new (std::nothrow) TypeList(list_, at_);
        return *out ? S_OK : E_OUTOFMEMORY;
    }

private:
    ~TypeList() { --g_objects; }
    std::atomic<long> references_ = 1;
    std::vector<Mode> list_;
    size_t at_;
};

// The only output of the filter. Shares the filter's lifetime.
class Pin final : public IPin, public IAMStreamConfig, public IKsPropertySet {
public:
    explicit Pin(Filter& filter);
    ~Pin();

    STDMETHODIMP QueryInterface(REFIID id, void** out) override;
    STDMETHODIMP_(ULONG) AddRef() override;
    STDMETHODIMP_(ULONG) Release() override;

    // IPin
    STDMETHODIMP Connect(IPin* receiver, const AM_MEDIA_TYPE* wanted) override;
    STDMETHODIMP ReceiveConnection(IPin*, const AM_MEDIA_TYPE*) override { return E_UNEXPECTED; }
    STDMETHODIMP Disconnect() override;
    STDMETHODIMP ConnectedTo(IPin** out) override;
    STDMETHODIMP ConnectionMediaType(AM_MEDIA_TYPE* out) override;
    STDMETHODIMP QueryPinInfo(PIN_INFO* out) override;
    STDMETHODIMP QueryDirection(PIN_DIRECTION* out) override {
        if (!out) return E_POINTER;
        *out = PINDIR_OUTPUT;
        return S_OK;
    }
    STDMETHODIMP QueryId(LPWSTR* out) override;
    STDMETHODIMP QueryAccept(const AM_MEDIA_TYPE* t) override;
    STDMETHODIMP EnumMediaTypes(IEnumMediaTypes** out) override;
    STDMETHODIMP QueryInternalConnections(IPin**, ULONG*) override { return E_NOTIMPL; }
    STDMETHODIMP EndOfStream() override { return E_UNEXPECTED; }
    STDMETHODIMP BeginFlush() override { return E_UNEXPECTED; }
    STDMETHODIMP EndFlush() override { return E_UNEXPECTED; }
    STDMETHODIMP NewSegment(REFERENCE_TIME, REFERENCE_TIME, double) override { return S_OK; }

    // IAMStreamConfig
    STDMETHODIMP SetFormat(AM_MEDIA_TYPE* t) override;
    STDMETHODIMP GetFormat(AM_MEDIA_TYPE** out) override;
    STDMETHODIMP GetNumberOfCapabilities(int* count, int* size) override;
    STDMETHODIMP GetStreamCaps(int index, AM_MEDIA_TYPE** out, BYTE* caps) override;

    // IKsPropertySet
    STDMETHODIMP Set(REFGUID, DWORD, LPVOID, DWORD, LPVOID, DWORD) override { return E_NOTIMPL; }
    STDMETHODIMP Get(REFGUID set, DWORD id, LPVOID, DWORD, LPVOID data, DWORD size, DWORD* returned) override;
    STDMETHODIMP QuerySupported(REFGUID set, DWORD id, DWORD* support) override;

    // Called by the filter with its lock held.
    HRESULT activate();
    void deactivate();
    bool connected() const { return peer_ != nullptr; }

private:
    HRESULT tryType(IPin* receiver, const Mode& m);
    HRESULT agreeOnMemory(IPin* receiver);
    void release();
    void stream();

    Filter& filter_;
    IPin* peer_ = nullptr;
    IMemInputPin* input_ = nullptr;
    IMemAllocator* memory_ = nullptr;
    Mode mode_;             // in use, or to be offered first
    bool chosen_ = false;   // set by the program through SetFormat
    HANDLE quit_ = nullptr;
    std::thread thread_;
};

class PinList final : public IEnumPins {
public:
    PinList(IPin* pin, bool done) : pin_(pin), done_(done) {
        pin_->AddRef();
        ++g_objects;
    }
    STDMETHODIMP QueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        *out = id == IID_IUnknown || id == IID_IEnumPins ? this : nullptr;
        if (!*out) return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ULONG(++references_); }
    STDMETHODIMP_(ULONG) Release() override {
        const long n = --references_;
        if (!n) delete this;
        return ULONG(n);
    }
    STDMETHODIMP Next(ULONG count, IPin** out, ULONG* fetched) override {
        if (!out || (count != 1 && !fetched)) return E_POINTER;
        ULONG n = 0;
        if (count && !done_) {
            pin_->AddRef();
            out[n++] = pin_;
            done_ = true;
        }
        if (fetched) *fetched = n;
        return n == count ? S_OK : S_FALSE;
    }
    STDMETHODIMP Skip(ULONG count) override {
        if (!count) return S_OK;
        const bool enough = count == 1 && !done_;
        done_ = true;
        return enough ? S_OK : S_FALSE;
    }
    STDMETHODIMP Reset() override {
        done_ = false;
        return S_OK;
    }
    STDMETHODIMP Clone(IEnumPins** out) override {
        if (!out) return E_POINTER;
        *out = new (std::nothrow) PinList(pin_, done_);
        return *out ? S_OK : E_OUTOFMEMORY;
    }

private:
    ~PinList() {
        pin_->Release();
        --g_objects;
    }
    std::atomic<long> references_ = 1;
    IPin* pin_;
    bool done_;
};

class Filter final : public IBaseFilter, public IAMFilterMiscFlags {
public:
    Filter() : pin(*this) { ++g_objects; }

    STDMETHODIMP QueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        if (id == IID_IUnknown || id == IID_IPersist || id == IID_IMediaFilter || id == IID_IBaseFilter) *out = static_cast<IBaseFilter*>(this);
        else if (id == IID_IAMFilterMiscFlags) *out = static_cast<IAMFilterMiscFlags*>(this);
        else {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return ULONG(++references_); }
    STDMETHODIMP_(ULONG) Release() override {
        const long n = --references_;
        if (!n) delete this;
        return ULONG(n);
    }

    STDMETHODIMP GetClassID(CLSID* out) override {
        if (!out) return E_POINTER;
        *out = kClassId;
        return S_OK;
    }
    STDMETHODIMP Stop() override {
        std::lock_guard guard(lock);
        if (state_ != State_Stopped) pin.deactivate();
        state_ = State_Stopped;
        return S_OK;
    }
    STDMETHODIMP Pause() override {
        std::lock_guard guard(lock);
        return pauseLocked();
    }
    STDMETHODIMP Run(REFERENCE_TIME start) override {
        std::lock_guard guard(lock);
        start_ = start;
        if (state_ == State_Stopped)
            if (const HRESULT hr = pauseLocked(); FAILED(hr)) return hr;
        state_ = State_Running;
        return S_OK;
    }
    STDMETHODIMP GetState(DWORD, FILTER_STATE* out) override {
        if (!out) return E_POINTER;
        *out = state_;
        return state_ == State_Paused ? VFW_S_CANT_CUE : S_OK;  // live pictures only flow while running
    }
    STDMETHODIMP SetSyncSource(IReferenceClock* clock) override {
        std::lock_guard guard(clockLock_);
        if (clock) clock->AddRef();
        if (clock_) clock_->Release();
        clock_ = clock;
        return S_OK;
    }
    STDMETHODIMP GetSyncSource(IReferenceClock** out) override {
        if (!out) return E_POINTER;
        std::lock_guard guard(clockLock_);
        *out = clock_;
        if (clock_) clock_->AddRef();
        return S_OK;
    }
    STDMETHODIMP EnumPins(IEnumPins** out) override {
        if (!out) return E_POINTER;
        *out = new (std::nothrow) PinList(&pin, false);
        return *out ? S_OK : E_OUTOFMEMORY;
    }
    STDMETHODIMP FindPin(LPCWSTR id, IPin** out) override {
        if (!out || !id) return E_POINTER;
        *out = nullptr;
        if (std::wcscmp(id, L"Capture") != 0) return VFW_E_NOT_FOUND;
        pin.AddRef();
        *out = &pin;
        return S_OK;
    }
    STDMETHODIMP QueryFilterInfo(FILTER_INFO* out) override {
        if (!out) return E_POINTER;
        std::lock_guard guard(lock);
        wcscpy_s(out->achName, name_);
        out->pGraph = graph_;
        if (graph_) graph_->AddRef();
        return S_OK;
    }
    STDMETHODIMP JoinFilterGraph(IFilterGraph* graph, LPCWSTR name) override {
        std::lock_guard guard(lock);
        graph_ = graph;  // not counted: the graph owns the filter
        wcsncpy_s(name_, name ? name : L"", _TRUNCATE);
        return S_OK;
    }
    STDMETHODIMP QueryVendorInfo(LPWSTR*) override { return E_NOTIMPL; }
    STDMETHODIMP_(ULONG) GetMiscFlags() override { return AM_FILTER_MISC_FLAGS_IS_SOURCE; }

    bool running() const { return state_ == State_Running; }
    bool stopped() const { return state_ == State_Stopped; }
    IFilterGraph* graph() const { return graph_; }
    // Time since the graph was started, or -1 without a clock.
    REFERENCE_TIME streamTime() {
        std::lock_guard guard(clockLock_);
        REFERENCE_TIME now = 0;
        if (!clock_ || FAILED(clock_->GetTime(&now))) return -1;
        return std::max<REFERENCE_TIME>(now - start_, 0);
    }

    std::recursive_mutex lock;  // state and connection; never taken by the streaming thread
    Pin pin;

private:
    ~Filter() {
        pin.deactivate();
        if (clock_) clock_->Release();
        --g_objects;
    }
    HRESULT pauseLocked() {
        if (state_ == State_Stopped && pin.connected())
            if (const HRESULT hr = pin.activate(); FAILED(hr)) return hr;
        state_ = State_Paused;
        return S_OK;
    }

    std::atomic<long> references_ = 1;
    std::atomic<FILTER_STATE> state_ = State_Stopped;
    std::atomic<REFERENCE_TIME> start_ = 0;
    std::mutex clockLock_;
    IReferenceClock* clock_ = nullptr;
    IFilterGraph* graph_ = nullptr;
    wchar_t name_[MAX_FILTER_NAME] = {};
};

// ---------------------------------------------------------------- pin

Pin::Pin(Filter& filter) : filter_(filter), mode_(modes().front()) { quit_ = CreateEventW(nullptr, TRUE, FALSE, nullptr); }

Pin::~Pin() {
    release();
    if (quit_) CloseHandle(quit_);
}

STDMETHODIMP Pin::QueryInterface(REFIID id, void** out) {
    if (!out) return E_POINTER;
    if (id == IID_IUnknown || id == IID_IPin) *out = static_cast<IPin*>(this);
    else if (id == IID_IAMStreamConfig) *out = static_cast<IAMStreamConfig*>(this);
    else if (id == IID_IKsPropertySet) *out = static_cast<IKsPropertySet*>(this);
    else {
        *out = nullptr;
        return E_NOINTERFACE;
    }
    AddRef();
    return S_OK;
}
STDMETHODIMP_(ULONG) Pin::AddRef() { return filter_.AddRef(); }
STDMETHODIMP_(ULONG) Pin::Release() { return filter_.Release(); }

void Pin::release() {
    if (memory_) memory_->Release();
    if (input_) input_->Release();
    if (peer_) peer_->Release();
    memory_ = nullptr;
    input_ = nullptr;
    peer_ = nullptr;
}

HRESULT Pin::agreeOnMemory(IPin* receiver) {
    if (receiver->QueryInterface(IID_IMemInputPin, reinterpret_cast<void**>(&input_)) != S_OK) return VFW_E_NO_TRANSPORT;
    ALLOCATOR_PROPERTIES want{}, got{};
    input_->GetAllocatorRequirements(&want);
    want.cBuffers = std::max(want.cBuffers, 3L);
    want.cbBuffer = std::max(want.cbBuffer, long(imageBytes(mode_.format)));
    want.cbAlign = std::max(want.cbAlign, 1L);
    // The receiver's memory first, then the standard allocator.
    for (int own = 0; own < 2; ++own) {
        const HRESULT hr = own ? CoCreateInstance(CLSID_MemoryAllocator, nullptr, CLSCTX_INPROC_SERVER, IID_IMemAllocator, reinterpret_cast<void**>(&memory_))
                               : input_->GetAllocator(&memory_);
        if (SUCCEEDED(hr) && memory_ && SUCCEEDED(memory_->SetProperties(&want, &got)) && got.cbBuffer >= long(imageBytes(mode_.format)) &&
            SUCCEEDED(input_->NotifyAllocator(memory_, FALSE)))
            return S_OK;
        if (memory_) memory_->Release();
        memory_ = nullptr;
    }
    return VFW_E_NO_ALLOCATOR;
}

HRESULT Pin::tryType(IPin* receiver, const Mode& m) {
    AM_MEDIA_TYPE t;
    HRESULT hr = fillType(m, t);
    if (FAILED(hr)) return hr;
    const Mode before = std::exchange(mode_, m);
    peer_ = receiver;
    peer_->AddRef();
    hr = receiver->ReceiveConnection(this, &t);
    clearType(t);
    if (SUCCEEDED(hr)) {
        hr = agreeOnMemory(receiver);
        if (SUCCEEDED(hr)) return S_OK;
        receiver->Disconnect();
    }
    release();
    mode_ = before;
    return hr;
}

STDMETHODIMP Pin::Connect(IPin* receiver, const AM_MEDIA_TYPE* wanted) {
    if (!receiver) return E_POINTER;
    std::lock_guard guard(filter_.lock);
    if (peer_) return VFW_E_ALREADY_CONNECTED;
    if (!filter_.stopped()) return VFW_E_NOT_STOPPED;
    PIN_DIRECTION direction;
    if (FAILED(receiver->QueryDirection(&direction)) || direction != PINDIR_INPUT) return VFW_E_INVALID_DIRECTION;

    if (Mode exact; wanted && wanted->formattype != kAny && parseType(*wanted, exact)) return tryType(receiver, exact);
    HRESULT result = VFW_E_NO_ACCEPTABLE_TYPES;
    std::vector<Mode> list{mode_};
    if (!chosen_) list.insert(list.end(), modes().begin(), modes().end());
    for (const auto& m : list) {
        AM_MEDIA_TYPE t;
        if (FAILED(fillType(m, t))) return E_OUTOFMEMORY;
        const bool ok = !wanted || allows(*wanted, t);
        clearType(t);
        if (!ok) continue;
        const HRESULT hr = tryType(receiver, m);
        if (SUCCEEDED(hr)) return S_OK;
        if (hr != VFW_E_TYPE_NOT_ACCEPTED && hr != E_FAIL && hr != E_INVALIDARG) result = hr;
    }
    return result;
}

STDMETHODIMP Pin::Disconnect() {
    std::lock_guard guard(filter_.lock);
    if (!filter_.stopped()) return VFW_E_NOT_STOPPED;
    if (!peer_) return S_FALSE;
    release();
    return S_OK;
}

STDMETHODIMP Pin::ConnectedTo(IPin** out) {
    if (!out) return E_POINTER;
    std::lock_guard guard(filter_.lock);
    *out = peer_;
    if (!peer_) return VFW_E_NOT_CONNECTED;
    peer_->AddRef();
    return S_OK;
}

STDMETHODIMP Pin::ConnectionMediaType(AM_MEDIA_TYPE* out) {
    if (!out) return E_POINTER;
    std::lock_guard guard(filter_.lock);
    *out = {};
    return peer_ ? fillType(mode_, *out) : VFW_E_NOT_CONNECTED;
}

STDMETHODIMP Pin::QueryPinInfo(PIN_INFO* out) {
    if (!out) return E_POINTER;
    filter_.AddRef();
    out->pFilter = &filter_;
    out->dir = PINDIR_OUTPUT;
    wcscpy_s(out->achName, L"Capture");
    return S_OK;
}

STDMETHODIMP Pin::QueryId(LPWSTR* out) {
    if (!out) return E_POINTER;
    constexpr wchar_t id[] = L"Capture";
    *out = static_cast<LPWSTR>(CoTaskMemAlloc(sizeof id));
    if (!*out) return E_OUTOFMEMORY;
    std::memcpy(*out, id, sizeof id);
    return S_OK;
}

STDMETHODIMP Pin::QueryAccept(const AM_MEDIA_TYPE* t) {
    if (!t) return E_POINTER;
    std::lock_guard guard(filter_.lock);
    Mode m;
    if (!parseType(*t, m)) return S_FALSE;
    return !peer_ || m.format == mode_.format ? S_OK : S_FALSE;
}

STDMETHODIMP Pin::EnumMediaTypes(IEnumMediaTypes** out) {
    if (!out) return E_POINTER;
    std::lock_guard guard(filter_.lock);
    *out = new (std::nothrow) TypeList(chosen_ || peer_ ? std::vector<Mode>{mode_} : modes(), 0);
    return *out ? S_OK : E_OUTOFMEMORY;
}

STDMETHODIMP Pin::SetFormat(AM_MEDIA_TYPE* t) {
    std::lock_guard guard(filter_.lock);
    if (!filter_.stopped()) return VFW_E_NOT_STOPPED;
    if (!t) {  // back to the defaults
        chosen_ = false;
        if (!peer_) mode_ = modes().front();
        return S_OK;
    }
    Mode m;
    if (!parseType(*t, m)) return VFW_E_INVALIDMEDIATYPE;
    if (peer_ && !(m == mode_)) {
        AM_MEDIA_TYPE full;
        if (FAILED(fillType(m, full))) return E_OUTOFMEMORY;
        const HRESULT accepted = peer_->QueryAccept(&full);
        clearType(full);
        if (accepted != S_OK || !filter_.graph()) return VFW_E_INVALIDMEDIATYPE;
        mode_ = m;
        chosen_ = true;
        return filter_.graph()->Reconnect(this);
    }
    mode_ = m;
    chosen_ = true;
    return S_OK;
}

STDMETHODIMP Pin::GetFormat(AM_MEDIA_TYPE** out) {
    if (!out) return E_POINTER;
    std::lock_guard guard(filter_.lock);
    return newType(mode_, out);
}

STDMETHODIMP Pin::GetNumberOfCapabilities(int* count, int* size) {
    if (!count || !size) return E_POINTER;
    *count = int(modes().size());
    *size = sizeof(VIDEO_STREAM_CONFIG_CAPS);
    return S_OK;
}

STDMETHODIMP Pin::GetStreamCaps(int index, AM_MEDIA_TYPE** out, BYTE* caps) {
    if (!out || !caps) return E_POINTER;
    if (index < 0) return E_INVALIDARG;
    if (index >= int(modes().size())) return S_FALSE;
    const Mode& m = modes()[size_t(index)];
    const SIZE size{m.format.width, m.format.height};
    const auto bytes = LONGLONG(imageBytes(m.format)) * 8;
    auto& c = *reinterpret_cast<VIDEO_STREAM_CONFIG_CAPS*>(caps);
    c = {};
    c.guid = FORMAT_VideoInfo;
    c.VideoStandard = AnalogVideo_None;
    c.InputSize = c.MinCroppingSize = c.MaxCroppingSize = c.MinOutputSize = c.MaxOutputSize = size;
    c.CropGranularityX = c.CropAlignX = c.OutputGranularityX = 4;
    c.CropGranularityY = c.CropAlignY = c.OutputGranularityY = 4;
    c.MinFrameInterval = m.interval;
    c.MaxFrameInterval = kLongest;
    c.MinBitsPerSecond = LONG(std::min<LONGLONG>(bytes * 5, MAXLONG));
    c.MaxBitsPerSecond = LONG(std::min<LONGLONG>(bytes * (kSecond / m.interval), MAXLONG));
    return newType(m, out);
}

STDMETHODIMP Pin::Get(REFGUID set, DWORD id, LPVOID, DWORD, LPVOID data, DWORD size, DWORD* returned) {
    if (set != kPinProperties) return E_PROP_SET_UNSUPPORTED;
    if (id != kPinCategory) return E_PROP_ID_UNSUPPORTED;
    if (!data && !returned) return E_POINTER;
    if (returned) *returned = sizeof(GUID);
    if (!data) return S_OK;
    if (size < sizeof(GUID)) return E_UNEXPECTED;
    std::memcpy(data, &PIN_CATEGORY_CAPTURE, sizeof(GUID));
    return S_OK;
}

STDMETHODIMP Pin::QuerySupported(REFGUID set, DWORD id, DWORD* support) {
    if (set != kPinProperties) return E_PROP_SET_UNSUPPORTED;
    if (id != kPinCategory) return E_PROP_ID_UNSUPPORTED;
    if (support) *support = KSPROPERTY_SUPPORT_GET;
    return S_OK;
}

HRESULT Pin::activate() {
    if (!memory_ || !quit_) return VFW_E_NO_ALLOCATOR;
    if (const HRESULT hr = memory_->Commit(); FAILED(hr)) return hr;
    ResetEvent(quit_);
    try {
        thread_ = std::thread([this] { stream(); });
    } catch (const std::exception&) {
        memory_->Decommit();
        return E_OUTOFMEMORY;
    }
    return S_OK;
}

void Pin::deactivate() {
    if (!thread_.joinable()) return;
    SetEvent(quit_);
    memory_->Decommit();  // frees the thread if it waits for a buffer
    thread_.join();
}

void Pin::stream() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer) timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    LARGE_INTEGER frequency, counter;
    QueryPerformanceFrequency(&frequency);
    const auto now = [&] {
        QueryPerformanceCounter(&counter);
        return counter.QuadPart / frequency.QuadPart * kSecond + counter.QuadPart % frequency.QuadPart * kSecond / frequency.QuadPart;
    };
    try {
        PictureReader reader;
        const Mode mode = mode_;
        const bool fast = mode.interval < kSecond / 35;
        const auto bytes = long(imageBytes(mode.format));
        REFERENCE_TIME next = now(), last = -1;
        bool first = true;
        while (WaitForSingleObject(quit_, 0) != WAIT_OBJECT_0) {
            if (!filter_.running()) {
                WaitForSingleObject(quit_, 5);
                next = now();
                first = true;
                last = -1;
                continue;
            }
            if (const REFERENCE_TIME wait = next - now(); wait > 0) {
                LARGE_INTEGER due;
                due.QuadPart = -wait;
                const HANDLE handles[] = {quit_, timer};
                if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForMultipleObjects(2, handles, FALSE, INFINITE);
                else WaitForSingleObject(quit_, DWORD(wait / 10'000));
                continue;
            }
            next = std::max(next + mode.interval, now() - mode.interval);  // never tries to catch up a backlog

            IMediaSample* sample = nullptr;
            if (FAILED(memory_->GetBuffer(&sample, nullptr, nullptr, 0))) {
                WaitForSingleObject(quit_, 5);
                continue;
            }
            BYTE* data = nullptr;
            HRESULT hr = S_OK;
            if (SUCCEEDED(sample->GetPointer(&data)) && sample->GetSize() >= bytes) {
                reader.read(mode.format, fast, data);
                sample->SetActualDataLength(bytes);
                REFERENCE_TIME start = filter_.streamTime();
                if (start >= 0) {
                    start = std::max(start, last + 1);
                    last = start;
                    REFERENCE_TIME end = start + mode.interval;
                    sample->SetTime(&start, &end);
                } else {
                    sample->SetTime(nullptr, nullptr);
                }
                sample->SetMediaTime(nullptr, nullptr);
                sample->SetSyncPoint(TRUE);
                sample->SetPreroll(FALSE);
                sample->SetDiscontinuity(first);
                first = false;
                hr = input_->Receive(sample);
            }
            sample->Release();
            if (hr != S_OK) WaitForSingleObject(quit_, 10);  // the receiver is flushing or stopping
        }
    } catch (const std::exception&) {
        // Out of memory: the picture stands still, the program using the camera keeps running.
    }
    if (timer) CloseHandle(timer);
    CoUninitialize();
}

// ---------------------------------------------------------------- class factory

class Factory final : public IClassFactory {
public:
    STDMETHODIMP QueryInterface(REFIID id, void** out) override {
        if (!out) return E_POINTER;
        *out = id == IID_IUnknown || id == IID_IClassFactory ? this : nullptr;
        return *out ? S_OK : E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }
    STDMETHODIMP CreateInstance(IUnknown* outer, REFIID id, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (outer) return CLASS_E_NOAGGREGATION;
        try {
            auto* filter = new Filter;
            const HRESULT hr = filter->QueryInterface(id, out);
            filter->Release();
            return hr;
        } catch (const std::exception&) {
            return E_OUTOFMEMORY;
        }
    }
    STDMETHODIMP LockServer(BOOL on) override {
        on ? ++g_locks : --g_locks;
        return S_OK;
    }
};

Factory g_factory;

}  // namespace

STDAPI DllGetClassObject(REFCLSID id, REFIID interfaceId, void** out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    return id == kClassId ? g_factory.QueryInterface(interfaceId, out) : CLASS_E_CLASSNOTAVAILABLE;
}

STDAPI DllCanUnloadNow() { return g_objects == 0 && g_locks == 0 ? S_OK : S_FALSE; }

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, void*) {
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(module);
    return TRUE;
}
