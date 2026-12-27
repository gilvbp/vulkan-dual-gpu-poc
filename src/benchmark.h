#pragma once
#include "options.h"
#include <map>
#include <vector>
#include <chrono>
#include <cmath>
#include <stdexcept>

using Clock = std::chrono::steady_clock;
using Time = Clock::time_point;
inline double elapsed(Time t, Time end = Clock::now()) {
    return std::chrono::duration<double, std::milli>(end - t).count();
}
struct Stats {
    size_t count{};
    double mean{}, median{}, p95{}, p99{}, minimum{}, maximum{};
};
Stats summarize(std::vector<double>);
struct Report {
    FrameSpec spec;
    std::string requested, backend, sync, render, present, mode, detail, error;
    std::string renderUUID, presentUUID, renderDriver, presentDriver;
    bool validation = false;
    unsigned frames{};
    std::map<std::string, Stats> metrics;
    void add(const std::string&, std::vector<double>);
    void scalar(const std::string& name, double value) { add(name, {value}); }
};
void save(const std::string& prefix, const std::vector<Report>& reports);

struct Sample {
    Time start{}, completed{};
    double render{}, pack{}, local{}, blit = NAN, sync{}, copy = NAN, acquire = NAN, present = NAN, backpressure{};
    double peer = NAN, staging = NAN;
    double cpu = NAN, bVram = NAN, aVram = NAN;
};
void aggregate(Report&, const std::vector<Sample>&, Time start, double ms, double cpuMs);
double processMs();
// NVLink counters are in KiB of data. Tolerates rounding, never a fallback to PCIe.
inline bool nvlinkCarried(double kib, double payloadKib) { return payloadKib > 0 && kib >= payloadKib * .95; }
uint64_t checksum(const void* data, size_t bytes);
struct IntegrityError : std::runtime_error {
    using std::runtime_error::runtime_error;
};
void verifyFrame(FrameSpec, unsigned id, const void* b, const void* a);
