#pragma once
#include "benchmark.h"
#include "gpu_select.h"
#include <thread>
#include <condition_variable>
#include <mutex>
#include <optional>

// Data {tx, rx} summed over all links, in KiB since driver load. Empty without NVML support.
std::optional<std::array<double, 2>> nvlinkKib(const std::string& pci);

// Poll wrapping counters off the submission thread. Missing counters stay NaN.
class Telemetry {
    struct Field {
        double previous = NAN, total = NAN;
    };
#ifdef POC_NVML
    void* devices[2]{};
    bool ready = false;
#endif
    Field fields[2][4];
    std::mutex mutex;
    std::condition_variable cv;
    std::thread sampler;
    bool stop = false;
    unsigned polls = 0;
    void poll();
    void join();

  public:
    Telemetry(const PhysicalGpuInfo& b, const PhysicalGpuInfo& a);
    ~Telemetry();
    void finish(Report&);
};
