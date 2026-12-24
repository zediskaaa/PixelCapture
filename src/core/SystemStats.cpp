#include "SystemStats.h"

#include <intrin.h>
#include <pdhmsg.h>
#include <psapi.h>

#include <algorithm>
#include <map>
#include <vector>

namespace pc {
namespace {

// Cycle counts are exact. GetProcessTimes only charges whole scheduler ticks and reports close to
// zero for threads that wake up briefly, as ours do for every frame.
uint64_t processCycles() {
    ULONG64 cycles = 0;
    QueryProcessCycleTime(GetCurrentProcess(), &cycles);
    return cycles;
}

}  // namespace

SystemStats::SystemStats() {
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    processors_ = std::max(1, int(info.dwNumberOfProcessors));
    if (PdhOpenQueryW(nullptr, 0, &query_) == ERROR_SUCCESS) {
        const auto path = std::format(L"\\GPU Engine(pid_{}_*)\\Utilization Percentage", GetCurrentProcessId());
        if (PdhAddEnglishCounterW(query_, path.c_str(), 0, &gpu_) != ERROR_SUCCESS) gpu_ = nullptr;
        PdhCollectQueryData(query_);
    }
    lastCpu_ = processCycles();
    lastTsc_ = __rdtsc();
}

SystemStats::~SystemStats() {
    if (query_) PdhCloseQuery(query_);
}

SystemSample SystemStats::sample() {
    SystemSample s;
    const uint64_t cpu = processCycles(), tsc = __rdtsc();
    if (tsc > lastTsc_) s.cpuPercent = 100.0 * double(cpu - lastCpu_) / double(tsc - lastTsc_) / processors_;
    lastCpu_ = cpu;
    lastTsc_ = tsc;

    PROCESS_MEMORY_COUNTERS_EX2 memory{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof memory)) {
        s.privateBytes = memory.PrivateUsage;
        s.workingSet = memory.PrivateWorkingSetSize;
    } else {
        PROCESS_MEMORY_COUNTERS_EX old{};
        GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&old), sizeof old);
        s.privateBytes = old.PrivateUsage;
        s.workingSet = old.WorkingSetSize;
    }

    if (gpu_ && PdhCollectQueryData(query_) == ERROR_SUCCESS) {
        DWORD bytes = 0, count = 0;
        if (PdhGetFormattedCounterArrayW(gpu_, PDH_FMT_DOUBLE, &bytes, &count, nullptr) == PDH_STATUS(PDH_MORE_DATA)) {
            std::vector<uint8_t> buffer(bytes);
            auto* items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buffer.data());
            if (PdhGetFormattedCounterArrayW(gpu_, PDH_FMT_DOUBLE, &bytes, &count, items) == ERROR_SUCCESS) {
                std::map<std::wstring, double> engines;
                for (DWORD i = 0; i < count; ++i) {
                    const std::wstring_view name = items[i].szName;
                    const auto at = name.find(L"engtype_");
                    if (at != name.npos && items[i].FmtValue.CStatus == ERROR_SUCCESS)
                        engines[std::wstring(name.substr(at + 8))] += items[i].FmtValue.doubleValue;
                }
                s.gpuPercent = 0;
                for (const auto& [engine, value] : engines) {
                    s.gpuPercent = std::max(s.gpuPercent, std::min(value, 100.0));
                    // AMD exposes its encoder as "Video Codec" or "Video Encode" depending on the driver.
                    if (engine.find(L"Encode") != engine.npos || engine.find(L"Codec") != engine.npos)
                        s.gpuEncodePercent = std::max(s.gpuEncodePercent, std::min(value, 100.0));
                }
            }
        }
    }
    return s;
}

std::atomic<int64_t> freeDiskSpaceTestValue{-1};

uint64_t freeDiskSpace(const std::filesystem::path& dir) {
    if (const auto v = freeDiskSpaceTestValue.load(); v >= 0) return uint64_t(v);
    ULARGE_INTEGER available{};
    auto probe = dir;
    while (!probe.empty() && !GetDiskFreeSpaceExW(probe.c_str(), &available, nullptr, nullptr)) {
        const auto parent = probe.parent_path();
        if (parent == probe) return 0;
        probe = parent;
    }
    return available.QuadPart;
}

}  // namespace pc
