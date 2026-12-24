#include "Common.h"

#include <avrt.h>

#include <cstdio>
#include <mutex>

extern "C" {
#include <libavutil/error.h>
}

namespace pc {
namespace {

std::mutex g_logMutex;
FILE* g_logFile = nullptr;
bool g_logStderr = false;
constexpr long kMaxLogBytes = 2 * 1024 * 1024;

int64_t qpcFrequency() {
    static const int64_t f = [] {
        LARGE_INTEGER v;
        QueryPerformanceFrequency(&v);
        return v.QuadPart;
    }();
    return f;
}

}  // namespace

Ticks qpcToTicks(int64_t qpc) {
    const int64_t f = qpcFrequency();
    return (qpc / f) * kTicksPerSecond + (qpc % f) * kTicksPerSecond / f;
}

Ticks nowTicks() {
    LARGE_INTEGER v;
    QueryPerformanceCounter(&v);
    return qpcToTicks(v.QuadPart);
}

std::string toUtf8(std::wstring_view text) {
    if (text.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring toWide(std::string_view text) {
    if (text.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0);
    std::wstring out(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), int(text.size()), out.data(), n);
    return out;
}

std::string pathUtf8(const std::filesystem::path& path) { return toUtf8(path.native()); }

std::string hresultText(HRESULT hr) {
    wchar_t* buffer = nullptr;
    const DWORD n = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
        DWORD(hr), MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US), reinterpret_cast<wchar_t*>(&buffer), 0, nullptr);
    std::string text;
    if (n && buffer) {
        std::wstring_view view(buffer, n);
        while (!view.empty() && (view.back() == L'\n' || view.back() == L'\r' || view.back() == L' ')) view.remove_suffix(1);
        text = toUtf8(view);
    }
    if (buffer) LocalFree(buffer);
    const auto code = std::format("0x{:08X}", unsigned(hr));
    return text.empty() ? code : text + " (" + code + ")";
}

std::string avErrorText(int code) {
    char buffer[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(code, buffer, sizeof buffer);
    return buffer;
}

void checkHr(HRESULT hr, const char* what) {
    if (FAILED(hr)) throw Error(std::string(what) + ": " + hresultText(hr));
}

int checkAv(int code, const char* what) {
    if (code < 0) throw Error(std::string(what) + ": " + avErrorText(code));
    return code;
}

void setLogFile(const std::filesystem::path& path) {
    std::lock_guard lock(g_logMutex);
    if (g_logFile) fclose(g_logFile);
    g_logFile = nullptr;
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (std::filesystem::file_size(path, ec) > uintmax_t(kMaxLogBytes) && !ec) {
        auto old = path;
        old += L".old";
        std::filesystem::rename(path, old, ec);
    }
    g_logFile = _wfsopen(path.c_str(), L"ab", _SH_DENYNO);
}

void setLogToStderr(bool enabled) { g_logStderr = enabled; }

void logMessage(LogLevel level, const std::string& text) {
    static constexpr const char* names[] = {"DEBUG", "INFO", "WARN", "ERROR"};
    SYSTEMTIME t;
    GetLocalTime(&t);
    const auto line = std::format("{:04}-{:02}-{:02} {:02}:{:02}:{:02}.{:03} [{}] {}\n", t.wYear, t.wMonth, t.wDay,
                                  t.wHour, t.wMinute, t.wSecond, t.wMilliseconds, names[int(level)], text);
    std::lock_guard lock(g_logMutex);
    if (g_logFile) {
        fwrite(line.data(), 1, line.size(), g_logFile);
        fflush(g_logFile);
    }
    if (g_logStderr) fwrite(line.data(), 1, line.size(), stderr);
}

MmcssScope::MmcssScope(const wchar_t* task) {
    DWORD index = 0;
    handle_ = AvSetMmThreadCharacteristicsW(task, &index);
}
MmcssScope::~MmcssScope() {
    if (handle_) AvRevertMmThreadCharacteristics(handle_);
}

PreciseTimer::PreciseTimer() {
    timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer_) timer_ = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
}
PreciseTimer::~PreciseTimer() {
    if (timer_) CloseHandle(timer_);
}

bool PreciseTimer::waitUntil(Ticks deadline, HANDLE cancel) {
    const Ticks remaining = deadline - nowTicks();
    if (remaining <= 0) return !cancel || WaitForSingleObject(cancel, 0) != WAIT_OBJECT_0;
    LARGE_INTEGER due;
    due.QuadPart = -remaining;
    SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE);
    if (!cancel) {
        WaitForSingleObject(timer_, INFINITE);
        return true;
    }
    HANDLE handles[] = {cancel, timer_};
    return WaitForMultipleObjects(2, handles, FALSE, INFINITE) != WAIT_OBJECT_0;
}

void nameThread(const wchar_t* name) { SetThreadDescription(GetCurrentThread(), name); }

DWORD windowsBuild() {
    static const DWORD build = [] {
        using Fn = LONG(WINAPI*)(OSVERSIONINFOW*);
        OSVERSIONINFOW info{sizeof info};
        if (auto fn = reinterpret_cast<Fn>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion"))) fn(&info);
        return info.dwBuildNumber;
    }();
    return build;
}

}  // namespace pc
