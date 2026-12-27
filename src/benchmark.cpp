#include "benchmark.h"
#include <algorithm>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <format>
#include <iostream>
#include <numeric>
#include <cstring>

double processMs() {
    timespec t{};
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
    return double(t.tv_sec) * 1e3 + t.tv_nsec / 1e6;
}
Stats summarize(std::vector<double> v) {
    std::erase_if(v, [](double x) { return !std::isfinite(x); });
    if (v.empty())
        return {};
    std::ranges::sort(v);
    auto percentile = [&](double p) {
        double pos = (v.size() - 1) * p;
        return std::lerp(v[size_t(pos)], v[size_t(std::ceil(pos))], pos - std::floor(pos));
    };
    return {v.size(),        std::accumulate(v.begin(), v.end(), 0.) / v.size(),
            percentile(.5),  percentile(.95),
            percentile(.99), v.front(),
            v.back()};
}
void Report::add(const std::string& name, std::vector<double> values) {
    auto stats = summarize(std::move(values));
    if (stats.count)
        metrics[name] = stats;
}
void aggregate(Report& r, const std::vector<Sample>& samples, Time start, double ms, double cpuMs) {
    r.frames = samples.size();
    auto series = [&](std::string name, auto field) {
        std::vector<double> v;
        v.reserve(samples.size());
        for (auto& sample : samples)
            v.push_back(field(sample));
        r.add(name, std::move(v));
    };
    series("gpu_render_ms", [](auto& s) { return s.render; });
    series("gpu_b_pack_ms", [](auto& s) { return s.pack; });
    series("gpu_a_local_copy_ms", [](auto& s) { return s.local; });
    series("gpu_transfer_ms", [](auto& s) { return s.pack + s.local + (std::isnan(s.peer) ? 0. : s.peer + s.staging); });
    series("gpu_peer_copy_ms", [](auto& s) { return s.peer; });
    series("gpu_a_staging_copy_ms", [](auto& s) { return s.staging; });
    series("cpu_copy_ms", [](auto& s) { return s.copy; });
    series("sync_cpu_ms", [](auto& s) { return s.sync; });
    series("slot_wait_ms", [](auto& s) { return s.backpressure; });
    series("gpu_blit_ms", [](auto& s) { return s.blit; });
    series("acquire_ms", [](auto& s) { return s.acquire; });
    series("present_ms", [](auto& s) { return s.present; });
    series("end_to_end_ms", [](auto& s) { return elapsed(s.start, s.completed); });
    series("cpu_pct", [](auto& s) { return s.cpu; });
    series("b_vram_mib", [](auto& s) { return s.bVram; });
    series("a_vram_mib", [](auto& s) { return s.aVram; });
    std::vector<double> intervals, fps, bw;
    for (auto& s : samples) {
        double interval = elapsed(start, s.completed);
        if (interval > 0) {
            intervals.push_back(interval);
            fps.push_back(1000. / interval);
            bw.push_back(double(r.spec.bytes()) / interval / 1e6);
        }
        start = s.completed;
    }
    r.add("completion_interval_ms", std::move(intervals));
    r.add("instant_fps", std::move(fps));
    r.add("instant_gb_s", std::move(bw));
    r.scalar("elapsed_ms", ms);
    r.scalar("throughput_fps", r.frames * 1000. / ms);
    r.scalar("effective_gb_s", double(r.spec.bytes()) * r.frames / ms / 1e6);
    r.scalar("process_cpu_pct", 100. * cpuMs / ms);
}
static std::string quote(std::string_view value, bool csv = false) {
    std::string out = "\"";
    for (unsigned char c : value) {
        if (c == '"')
            out += csv ? "\"\"" : "\\\"";
        else if (c == '\\' && !csv)
            out += "\\\\";
        else if (c < 32)
            out += ' ';
        else
            out += c;
    }
    return out + '"';
}
void save(const std::string& prefix, const std::vector<Report>& reports) {
    auto folder = std::filesystem::path(prefix).parent_path();
    if (!folder.empty())
        std::filesystem::create_directories(folder);
    std::ofstream json, csv;
    json.exceptions(std::ios::failbit | std::ios::badbit);
    csv.exceptions(std::ios::failbit | std::ios::badbit);
    json.open(prefix + ".json");
    csv.open(prefix + ".csv");
    json.precision(12);
    csv.precision(12);
    csv << "requested,backend,render,present,mode,sync,format,width,height,frames,render_uuid,present_uuid,render_"
           "driver,present_driver,validation,detail,error,metric,count,mean,median,p95,p99,min,max\n";
    json << "[\n";
    bool first = true;
    for (const auto& r : reports) {
        if (!first)
            json << ",\n";
        first = false;
        json << "  {";
        std::string line;
        auto field = [&](std::string_view name, std::string_view value) {
            json << quote(name) << ':' << quote(value) << ',';
            line += quote(value, true) + ',';
        };
        field("requested", r.requested);
        field("backend", r.backend);
        field("render", r.render);
        field("present", r.present);
        field("mode", r.mode);
        field("sync", r.sync);
        field("format", r.spec.name());
        json << "\"width\":" << r.spec.width << ",\"height\":" << r.spec.height << ",\"frames\":" << r.frames
             << ',';
        line += std::format("{},{},{},", r.spec.width, r.spec.height, r.frames);
        field("render_uuid", r.renderUUID);
        field("present_uuid", r.presentUUID);
        field("render_driver", r.renderDriver);
        field("present_driver", r.presentDriver);
        field("validation", r.validation ? "on" : "off");
        field("detail", r.detail);
        field("error", r.error);
        json << "\"metrics\":{";
        bool comma = false;
        for (auto& [name, s] : r.metrics) {
            if (comma)
                json << ',';
            comma = true;
            json << "\n    " << quote(name) << ":{\"count\":" << s.count << ",\"mean\":" << s.mean
                 << ",\"median\":" << s.median << ",\"p95\":" << s.p95 << ",\"p99\":" << s.p99
                 << ",\"min\":" << s.minimum << ",\"max\":" << s.maximum << '}';
            csv << line << name << ',' << s.count << ',' << s.mean << ',' << s.median << ',' << s.p95 << ','
                << s.p99 << ',' << s.minimum << ',' << s.maximum << '\n';
        }
        if (r.metrics.empty())
            csv << line << ",,,,,,,\n";
        json << "\n  }}";
    }
    json << "\n]\n";
    json.close();
    csv.close();
}
uint64_t checksum(const void* data, size_t bytes) {
    uint64_t h = 14695981039346656037ull;
    for (size_t i = 0; i < bytes; ++i)
        h = (h ^ static_cast<const unsigned char*>(data)[i]) * 1099511628211ull;
    return h;
}
void verifyFrame(FrameSpec s, unsigned id, const void* b, const void* a) {
    auto h1 = checksum(b, s.bytes()), h2 = checksum(a, s.bytes());
    auto pa = static_cast<const unsigned char*>(a), pb = static_cast<const unsigned char*>(b);
    if (h1 != h2 || std::memcmp(a, b, s.bytes())) {
        auto byte = std::mismatch(pa, pa + s.bytes(), pb).first - pa;
        throw IntegrityError(std::format("frame {} checksum B={:#x} A={:#x}, first difference at ({},{})", id, h1,
                                         h2, byte / s.pixelSize() % s.width, byte / s.pixelSize() / s.width));
    }
    for (unsigned bit = 0; bit < std::min(24u, s.width); ++bit) {
        // Black/white in the first channel. For FP16 use the high byte.
        unsigned offset = bit * s.pixelSize() + (s.pixelSize() == 8);
        if (bool(pa[offset]) != bool(id & (1u << bit)))
            throw IntegrityError(std::format("stale frame {} at bit {}", id, bit));
    }
    std::cout << std::format("checksum frame={} B=A={:#018x}\n", id, h1);
}
