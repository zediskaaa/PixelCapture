#pragma once

#include <atomic>
#include "Common.h"

#include <pdh.h>

namespace pc {

struct SystemSample {
    double cpuPercent = 0;        // this process, relative to all logical processors
    double gpuPercent = -1;       // busiest GPU engine used by this process; -1 when unavailable
    double gpuEncodePercent = -1; // video encode engine only
    uint64_t privateBytes = 0;    // committed private memory
    uint64_t workingSet = 0;      // private working set where Windows reports it (as in Task Manager)
};

class SystemStats {
public:
    SystemStats();
    ~SystemStats();
    SystemStats(const SystemStats&) = delete;
    SystemStats& operator=(const SystemStats&) = delete;
    SystemSample sample();

private:
    PDH_HQUERY query_ = nullptr;
    PDH_HCOUNTER gpu_ = nullptr;
    uint64_t lastCpu_ = 0;
    uint64_t lastTsc_ = 0;
    int processors_ = 1;
};

uint64_t freeDiskSpace(const std::filesystem::path& dir);
// Lets the tests run into a full disk without filling one. Negative means: ask Windows.
extern std::atomic<int64_t> freeDiskSpaceTestValue;

}  // namespace pc
