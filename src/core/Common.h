#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wrl/client.h>

#include <cstdint>
#include <filesystem>
#include <format>
#include <stdexcept>
#include <string>
#include <string_view>

namespace pc {

using Microsoft::WRL::ComPtr;

// All timestamps are QueryPerformanceCounter values expressed in 100 ns units,
// the same unit WASAPI and Windows Graphics Capture use.
using Ticks = int64_t;
inline constexpr Ticks kTicksPerSecond = 10'000'000;
inline constexpr Ticks kTicksPerMs = 10'000;

Ticks nowTicks();
Ticks qpcToTicks(int64_t qpc);

struct Error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

std::string toUtf8(std::wstring_view text);
std::wstring toWide(std::string_view text);
std::string pathUtf8(const std::filesystem::path& path);

std::string hresultText(HRESULT hr);
std::string avErrorText(int code);

// Throw pc::Error describing `what` when the call failed.
void checkHr(HRESULT hr, const char* what);
int checkAv(int code, const char* what);

enum class LogLevel { Debug, Info, Warning, Error };
void setLogFile(const std::filesystem::path& path);
void setLogToStderr(bool enabled);
void logMessage(LogLevel level, const std::string& text);

template <class... A> void logInfo(std::format_string<A...> f, A&&... a) {
    logMessage(LogLevel::Info, std::format(f, std::forward<A>(a)...));
}
template <class... A> void logWarn(std::format_string<A...> f, A&&... a) {
    logMessage(LogLevel::Warning, std::format(f, std::forward<A>(a)...));
}
template <class... A> void logError(std::format_string<A...> f, A&&... a) {
    logMessage(LogLevel::Error, std::format(f, std::forward<A>(a)...));
}

// Balanced CoInitializeEx for worker threads.
class ComScope {
public:
    explicit ComScope(DWORD model = COINIT_MULTITHREADED) : hr_(CoInitializeEx(nullptr, model)) {}
    ~ComScope() { if (SUCCEEDED(hr_)) CoUninitialize(); }
    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;
private:
    HRESULT hr_;
};

// Registers the calling thread with the multimedia scheduler for its lifetime.
class MmcssScope {
public:
    explicit MmcssScope(const wchar_t* task);
    ~MmcssScope();
    MmcssScope(const MmcssScope&) = delete;
    MmcssScope& operator=(const MmcssScope&) = delete;
private:
    HANDLE handle_ = nullptr;
};

// Sub-millisecond waitable timer; falls back to the regular one before Windows 10 1803.
class PreciseTimer {
public:
    PreciseTimer();
    ~PreciseTimer();
    PreciseTimer(const PreciseTimer&) = delete;
    PreciseTimer& operator=(const PreciseTimer&) = delete;
    // Sleeps until `deadline`, or until `cancel` is signalled. Returns false when cancelled.
    bool waitUntil(Ticks deadline, HANDLE cancel = nullptr);
private:
    HANDLE timer_ = nullptr;
};

void nameThread(const wchar_t* name);
DWORD windowsBuild();

}  // namespace pc
