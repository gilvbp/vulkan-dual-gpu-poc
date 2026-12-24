#include "app.h"
#include "benchmark.h"
#include "transport.h"
#include "device_a_present.h"
#include "device_b_render.h"
#include "telemetry.h"
#include "round_trip.h"
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <algorithm>
#include <format>
#include <iostream>
#include <thread>

namespace {
struct Slot {
    Commands b, a;
    Resource local, verifyB, verifyA;
    SyncFd sync;
};
using Ring = std::array<Slot, ringSize>;

// Wait immediately on the submitted fences, not at the next reuse three frames later.
// The main thread never resets a fence or command pool until this observer releases it.
class Completions {
    Ring& ring;
    std::vector<Sample>& samples;
    std::atomic<unsigned> submitted{}, completed{};
    VkResult result = VK_SUCCESS;
    std::thread observer;
    void observe() {
        for (unsigned n = 0; n < samples.size(); ++n) {
            submitted.wait(n);
            if (submitted.load() == UINT32_MAX)
                return;
            auto& slot = ring[n % ringSize];
            result = slot.a.wait();
            samples[n].completed = Clock::now();
            if (result == VK_SUCCESS)
                result = slot.b.wait();
            if (result != VK_SUCCESS) {
                completed.store(UINT32_MAX);
                completed.notify_one();
                return;
            }
            completed.store(n + 1);
            completed.notify_one();
        }
    }

  public:
    Completions(Ring& r, std::vector<Sample>& s) : ring(r), samples(s), observer([this] { observe(); }) {}
    ~Completions() {
        submitted.store(UINT32_MAX);
        submitted.notify_one();
        observer.join();
    }
    void publish(unsigned count) {
        submitted.store(count);
        submitted.notify_one();
    }
    void wait(unsigned count) {
        for (;;) {
            unsigned n = completed.load();
            if (n == UINT32_MAX)
                vkCheck(result, "vkWaitForFences observer");
            if (n >= count)
                return;
            completed.wait(n);
        }
    }
};

// Covers exceptional exits and outstanding presentation operations. Never called per frame.
struct Drain {
    const Device& b;
    const Device& a;
    IFrameTransport& transport;
    ~Drain() {
        transport.drain();
        vkDeviceWaitIdle(b.vk);
        vkDeviceWaitIdle(a.vk);
    }
};

void execute(const Session& session, const Options& o, const Device& b, const Device& a, Report& report) {
    auto spec = report.spec;
    auto setup = Clock::now();
    auto transport = createTransport(b, a, spec, report.backend, o.localOnly);
    report.scalar("transport_setup_ms", elapsed(setup));
    report.detail = transport->detail;
    bool timeline = transport->timeline() && o.sync != "cpu";
    bool external = !transport->hostCopy() && !transport->timeline() && o.sync != "cpu";
    if (transport->timeline() ? o.sync == "sync-fd" : o.sync == "timeline")
        throw std::runtime_error(transport->name + " does not support --sync " + o.sync);
    if (transport->hostCopy() && o.sync == "sync-fd")
        throw std::runtime_error("host-visible requires --sync cpu or auto");
    if (external && (!syncSupport(b.gpu, true) || !syncSupport(a.gpu, false)))
        throw std::runtime_error("missing SYNC_FD, try --sync cpu for diagnosis");
    report.sync = timeline ? "timeline" : external ? "sync-fd" : "cpu";
    Renderer renderer;
    renderer.init(b, spec);
    Presentation wsi;
    if (o.wsi) {
        wsi.init(a, session, spec);
        report.detail += std::format(" WSI={}x{}", wsi.size().width, wsi.size().height);
    }
    auto usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (!localSupport(a.gpu, spec, usage))
        throw std::runtime_error("unsupported local target on A");
    Ring ring;
    for (auto& slot : ring) {
        slot.b.init(b);
        slot.a.init(a);
        slot.local.makeImage(a, spec, usage);
        if (external)
            slot.sync.init(b, a);
        if (o.checksum) {
            slot.verifyB.makeBuffer(b, spec.bytes(), VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, false, nullptr, 0,
                                    true);
            slot.verifyA.makeBuffer(a, spec.bytes(), VK_BUFFER_USAGE_TRANSFER_DST_BIT, true, false, nullptr, 0,
                                    true);
        }
    }
    Drain drain{b, a, *transport};
    std::vector<Sample> samples(o.frames);
    Completions completions(ring, samples);
    auto retire = [&](unsigned n) {
        auto& slot = ring[n % ringSize];
        auto& sample = samples[n];
        auto [render, pack] = slot.b.times();
        auto [local, blit] = slot.a.times();
        sample.render = render;
        sample.pack = pack;
        sample.local = local;
        auto [peer, staging] = transport->peerTimes(n % ringSize);
        sample.peer = peer;
        sample.staging = staging;
        if (o.wsi)
            sample.blit = blit;
        if (o.checksum)
            verifyFrame(spec, n + 1, slot.verifyB.mapped, slot.verifyA.mapped);
    };
    std::cout << std::format("RUN GPU{} -> GPU{} {} {} {}x{} {} {} {}\n", b.gpu.index, a.gpu.index, transport->name,
                             report.sync, spec.width, spec.height, spec.name(), report.mode, report.detail)
              << std::flush;
    Telemetry counters(b.gpu, a.gpu);
    double cpuStart = processMs(), prevCpu = cpuStart;
    Time start = Clock::now(), prev = start;
    for (unsigned n = 0; n < o.frames; ++n) {
        if (o.wsi) {
            glfwPollEvents();
            if (glfwWindowShouldClose(session.window))
                throw std::runtime_error("window closed");
        }
        unsigned i = n % ringSize;
        auto& slot = ring[i];
        auto& sample = samples[n];
        if (n >= ringSize) {
            auto before = Clock::now();
            completions.wait(n - ringSize + 1);
            sample.backpressure = elapsed(before);
            retire(n - ringSize);
        }
        sample.start = Clock::now();
        VkCommandBuffer cb = slot.b.begin();
        VkImage src = renderer.draw(cb, i, n + 1);
        slot.b.stamp(1);
        transport->send(cb, i, src, n >= ringSize);
        slot.b.stamp(2);
        if (o.checksum)
            download(cb, src, slot.verifyB.buffer, spec, true);
        SemaphoreOp ready;
        if (timeline)
            ready = transport->rendered(n + 1);
        else if (external)
            ready = {slot.sync.signal};
        slot.b.submit({}, ready);
        std::array<SemaphoreOp, 2> waits{};
        unsigned count = 0;
        auto before = Clock::now();
        if (external) {
            slot.sync.forward(b, a);
            waits[count++] = {slot.sync.wait};
        } else if (!timeline)
            vkCheck(slot.b.wait(), "vkWaitForFences B CPU sync");
        if (transport->timeline()) {
            transport->peerCopy(i, n + 1, !timeline);
            if (timeline)
                waits[count++] = transport->delivered(n + 1);
        }
        sample.sync = elapsed(before);
        if (transport->hostCopy()) {
            before = Clock::now();
            transport->bridge(i);
            sample.copy = elapsed(before);
        }
        if (o.wsi) {
            before = Clock::now();
            waits[count++] = {wsi.acquire(i)};
            sample.acquire = elapsed(before);
        }
        VkCommandBuffer ca = slot.a.begin();
        VkImage dst = slot.local.image;
        imageBarrier(ca, dst, VK_IMAGE_LAYOUT_UNDEFINED, dstLayout, 0, 0, transfer, writeCopy);
        transport->receive(ca, i, dst);
        imageBarrier(ca, dst, dstLayout, srcLayout, transfer, writeCopy, transfer, readCopy);
        slot.a.stamp(1);
        VkSemaphore finished = o.wsi ? wsi.blit(ca, dst, spec) : VK_NULL_HANDLE;
        slot.a.stamp(2);
        if (o.checksum)
            download(ca, dst, slot.verifyA.buffer, spec, true);
        slot.a.submit({waits.data(), count}, {finished});
        completions.publish(n + 1);
        if (o.wsi) {
            before = Clock::now();
            wsi.present();
            sample.present = elapsed(before);
        }
        if (!o.checksum && elapsed(prev) >= 50.) {
            Time now = Clock::now();
            double cpu = processMs();
            sample.cpu = 100 * (cpu - prevCpu) / elapsed(prev, now);
            prev = now;
            prevCpu = cpu;
            sample.bVram = b.vramMiB();
            sample.aVram = a.vramMiB();
        }
    }
    completions.wait(o.frames);
    double total = elapsed(start), cpu = processMs() - cpuStart;
    counters.finish(report);
    if (transport->name == "cuda-nvlink") {
        // Counters are global per GPU: NVLink traffic from another process could mask a PCIe fallback.
        double payload = double(spec.bytes()) * o.frames / 1024;
        auto tx = report.metrics.find("b_nvlink_tx_kib"), rx = report.metrics.find("a_nvlink_rx_kib");
        std::string link = "unverified";
        if (tx != report.metrics.end() && rx != report.metrics.end()) {
            double least = std::min(tx->second.mean, rx->second.mean);
            report.scalar("nvlink_payload_ratio", least / payload);
            link = nvlinkCarried(least, payload) ? "confirmed" : "NOT-CONFIRMED";
        }
        report.detail += " run NVLink=" + link;
        std::cout << std::format("NVLink {} for {:.0f} KiB of frames\n", link, payload);
    }
    for (unsigned n = o.frames > ringSize ? o.frames - ringSize : 0; n < o.frames; ++n)
        retire(n);
    report.frames = o.frames;
    if (o.checksum) {
        std::cout << "PASS " << report.frames << " frames\n";
        return;
    }
    auto& last = samples.back();
    if (std::isnan(last.cpu)) {
        last.cpu = 100 * (processMs() - prevCpu) / elapsed(prev);
        last.bVram = b.vramMiB();
        last.aVram = a.vramMiB();
    }
    aggregate(report, samples, start, total, cpu);
    for (auto& [name, s] : report.metrics)
        std::cout << std::format(
            "  {} n={} mean={:.4f} median={:.4f} p95={:.4f} p99={:.4f} min={:.4f} max={:.4f}\n", name, s.count,
            s.mean, s.median, s.p95, s.p99, s.minimum, s.maximum);
}

Report describeRun(const Options& o, const Device& b, const Device& a, FrameSpec spec) {
    Report report;
    report.spec = spec;
    report.render = b.gpu.pci.empty() ? b.gpu.uuid : b.gpu.pci;
    report.present = a.gpu.pci.empty() ? a.gpu.uuid : a.gpu.pci;
    report.renderUUID = b.gpu.uuid;
    report.presentUUID = a.gpu.uuid;
    report.renderDriver = b.gpu.driver;
    report.presentDriver = a.gpu.driver;
    report.validation = o.validation;
    report.sync = o.sync;
    return report;
}

bool runRoundTrip(const Session& session, const Options& o, const Device& b, const Device& a,
                  std::vector<Report>& reports) {
    auto report = describeRun(o, b, a, o.spec);
    report.requested = report.backend = "nvlink-round-trip";
    report.mode = "round-trip";
    report.sync = "timeline";
    unsigned errors = session.errors.load();
    try {
        roundTrip(b, a, o.roundTrip, o, report);
        if (session.errors.load() != errors)
            throw std::runtime_error("validation layer reported errors");
    } catch (const IntegrityError&) {
        throw;
    } catch (const std::runtime_error& e) {
        report.error = e.what();
        std::cerr << std::format("FAILED round-trip: {}\n", e.what());
    }
    reports.push_back(std::move(report));
    return reports.back().error.empty();
}

bool runCase(const Session& session, const Options& o, const Device& b, const Device& a, FrameSpec spec,
             std::string_view request, std::vector<Report>& reports) {
    for (auto backend : backends) {
        if (request != "auto" && request != backend)
            continue;
        if (o.localOnly &&
            (std::string_view(backend) == "gbm-dmabuf" || std::string_view(backend) == "host-visible"))
            continue;
        auto report = describeRun(o, b, a, spec);
        report.requested = request;
        report.backend = backend;
        report.mode = o.wsi ? "wayland-fifo" : "headless";
        unsigned errors = session.errors.load();
        std::clog << std::format("SETUP GPU{} -> GPU{} {} {}x{} {}\n", b.gpu.index, a.gpu.index, backend,
                                 spec.width, spec.height, spec.name());
        try {
            execute(session, o, b, a, report);
            if (session.errors.load() != errors)
                throw std::runtime_error("validation layer reported errors");
            reports.push_back(std::move(report));
            return true;
        } catch (const IntegrityError&) {
            throw;
        } catch (const std::runtime_error& e) {
            report.error = e.what();
            std::cerr << std::format("FAILED {}: {}\n", backend, e.what());
            reports.push_back(std::move(report));
            if (session.errors.load() != errors)
                return false;
        }
    }
    return false;
}
} // namespace

int run(Options o) {
    Session session;
    session.init(o);
    auto gpus = GpuSelect::enumerate(session.instance);
    if (o.probe) {
        probe(session.instance, gpus, o.spec);
        return session.errors.load() ? 2 : 0;
    }
    auto from = GpuSelect::resolve(gpus, o.render), to = GpuSelect::resolve(gpus, o.present);
    if (gpus[from].uuid == gpus[to].uuid && !o.sameGpu)
        throw std::runtime_error("select two different GPUs or use --allow-same-gpu");
    std::vector<Report> reports;
    bool ok = true;
    for (unsigned dir = 0; dir < (o.all ? 2u : 1u); ++dir) {
        Device b(gpus[from]), a(gpus[to]);
        b.init(true);
        a.init(false, session.surface);
        if (o.roundTrip)
            ok = runRoundTrip(session, o, b, a, reports);
        else if (o.all) {
            for (VkExtent2D size : {VkExtent2D{1920, 1080}, {2560, 1440}, {3840, 2160}}) {
                FrameSpec spec{size.width, size.height, o.spec.format};
                bool any = false;
                for (auto name : backends) {
                    if (o.backend != "auto" && o.backend != name)
                        continue;
                    any |= runCase(session, o, b, a, spec, name, reports);
                }
                ok &= any;
            }
            std::swap(from, to);
        } else
            ok = runCase(session, o, b, a, o.spec, o.backend, reports);
    }
    if (o.benchmark) {
        save(o.output, reports);
        std::cout << "Reports " << o.output << ".{json,csv}\n";
    }
    if (o.validation)
        std::cout << "Validation errors=" << session.errors.load() << '\n';
    return ok && !session.errors.load() ? 0 : 2;
}
