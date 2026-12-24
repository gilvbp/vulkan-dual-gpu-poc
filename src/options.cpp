#include "options.h"
#include <algorithm>
#include <charconv>
#include <iostream>
#include <stdexcept>

std::string_view FrameSpec::name() const {
    for (size_t i = 0; i < formats.size(); ++i)
        if (format == formats[i])
            return formatNames[i];
    throw std::runtime_error("unknown VkFormat");
}

void usage() {
    std::cout << R"(dual-gpu-poc [--probe | --benchmark | --benchmark-all] [options]
  --render-gpu 1 --present-gpu 0    Vulkan index or PCI DDDD:BB:DD.F
  --backend auto|cuda-nvlink|dmabuf-native|dmabuf-linear|dmabuf-buffer|gbm-dmabuf|host-visible
  --sync auto|timeline|sync-fd|cpu  timeline for cuda-nvlink, CPU fences for host-visible
  --format bgra8|rgba8|rgb10a2|rgba16f
  --width 1920 --height 1080 --frames 300
  --present | --headless            Wayland FIFO or transfer only
  --validation --checksum           integrity mode, separate from benchmarks
  --output reports/benchmark        prefix for .json and .csv
  --allow-same-gpu                  explicit single-GPU control (two VkDevices)
  --round-trip 2                    send one frame to --process-gpu and return N generated stand-ins
  --process-gpu 0                   alias of --present-gpu. In a round trip, --render-gpu also presents
  --device-local-only               require B to export device-local Vulkan memory
Benchmarks default to headless. --benchmark-all runs both directions and three resolutions.
)";
}
Options parse(int argc, const char* const* argv) {
    Options o;
    bool wsi = false, headless = false;
    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        auto value = [&]() -> std::string_view {
            if (++i >= argc || !*argv[i] || std::string_view(argv[i]).starts_with("--"))
                throw std::runtime_error("missing value: " + std::string(arg));
            return argv[i];
        };
        auto number = [&](uint32_t limit) {
            auto s = value();
            uint32_t n = 0;
            auto [p, e] = std::from_chars(s.data(), s.data() + s.size(), n);
            if (e != std::errc{} || p != s.data() + s.size() || !n || n > limit)
                throw std::runtime_error("out of range: " + std::string(arg));
            return n;
        };
        if (arg == "--help" || arg == "-h")
            o.help = true;
        else if (arg == "--probe")
            o.probe = true;
        else if (arg == "--benchmark")
            o.benchmark = true;
        else if (arg == "--benchmark-all")
            o.all = o.benchmark = true;
        else if (arg == "--validation")
            o.validation = true;
        else if (arg == "--checksum")
            o.checksum = true;
        else if (arg == "--allow-same-gpu")
            o.sameGpu = true;
        else if (arg == "--device-local-only")
            o.localOnly = true;
        else if (arg == "--present")
            wsi = true;
        else if (arg == "--headless")
            headless = true;
        else if (arg == "--render-gpu")
            o.render = value();
        else if (arg == "--present-gpu" || arg == "--process-gpu")
            o.present = value();
        else if (arg == "--width")
            o.spec.width = number(32768);
        else if (arg == "--height")
            o.spec.height = number(32768);
        else if (arg == "--frames")
            o.frames = number(1000000);
        else if (arg == "--round-trip")
            o.roundTrip = number(8);
        else if (arg == "--backend")
            o.backend = value();
        else if (arg == "--output")
            o.output = value();
        else if (arg == "--sync")
            o.sync = value();
        else if (arg == "--format") {
            auto name = value();
            auto it = std::ranges::find(formatNames, name);
            if (it == formatNames.end())
                throw std::runtime_error("invalid format");
            o.spec.format = formats[it - formatNames.begin()];
        } else
            throw std::runtime_error("unknown flag: " + std::string(arg));
    }
    if (o.backend != "auto" && std::ranges::find(backends, o.backend) == backends.end())
        throw std::runtime_error("invalid backend: " + o.backend);
    if (o.sync != "auto" && o.sync != "cpu" && o.sync != "sync-fd" && o.sync != "timeline")
        throw std::runtime_error("invalid sync");
    if (o.localOnly && (o.backend == "gbm-dmabuf" || o.backend == "host-visible"))
        throw std::runtime_error("--device-local-only requires a Vulkan exporter");
    if (o.checksum && o.benchmark)
        throw std::runtime_error("--checksum requires a separate run");
    if ((o.probe && (o.checksum || o.benchmark)) || (headless && wsi))
        throw std::runtime_error("conflicting modes");
    if (o.roundTrip && (o.probe || o.all || wsi || o.sameGpu || o.backend != "auto" || o.sync != "auto"))
        throw std::runtime_error("--round-trip is a separate headless mode with its own CUDA transport");
    o.wsi = !o.probe && !o.roundTrip && (wsi || (!headless && !o.benchmark));
    return o;
}
