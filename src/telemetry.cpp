#include "telemetry.h"
#include <climits>
#ifdef POC_NVML
#include <nvml.h>
#endif

std::optional<std::array<double, 2>> nvlinkKib([[maybe_unused]] const std::string& pci) {
#if defined(POC_NVML) && defined(NVML_FI_DEV_NVLINK_THROUGHPUT_DATA_TX)
    if (nvmlInit_v2() != NVML_SUCCESS)
        return {};
    nvmlDevice_t d{};
    nvmlFieldValue_t v[2]{};
    v[0].fieldId = NVML_FI_DEV_NVLINK_THROUGHPUT_DATA_TX;
    v[1].fieldId = NVML_FI_DEV_NVLINK_THROUGHPUT_DATA_RX;
    v[0].scopeId = v[1].scopeId = UINT_MAX;
    bool ok = !pci.empty() && nvmlDeviceGetHandleByPciBusId_v2(pci.c_str(), &d) == NVML_SUCCESS &&
              nvmlDeviceGetFieldValues(d, 2, v) == NVML_SUCCESS;
    for (auto& f : v)
        ok = ok && f.nvmlReturn == NVML_SUCCESS && f.valueType == NVML_VALUE_TYPE_UNSIGNED_LONG_LONG;
    nvmlShutdown();
    if (ok)
        return std::array{double(v[0].value.ullVal), double(v[1].value.ullVal)};
#endif
    return {};
}

Telemetry::Telemetry(const PhysicalGpuInfo& b, const PhysicalGpuInfo& a) {
#if defined(POC_NVML) && defined(NVML_FI_DEV_NVLINK_THROUGHPUT_DATA_TX)
    if (nvmlInit_v2() != NVML_SUCCESS)
        return;
    ready = true;
    const PhysicalGpuInfo* gpus[]{&b, &a};
    for (int i = 0; i < 2; ++i) {
        nvmlDevice_t d{};
        if (!gpus[i]->pci.empty() && nvmlDeviceGetHandleByPciBusId_v2(gpus[i]->pci.c_str(), &d) == NVML_SUCCESS)
            devices[i] = d;
    }
    if (!devices[0] && !devices[1])
        return;
    poll();
    sampler = std::thread([this] {
        std::unique_lock lock(mutex);
        while (!cv.wait_for(lock, std::chrono::milliseconds(50), [&] { return stop; }))
            poll();
    });
#else
    (void)b;
    (void)a;
#endif
}
void Telemetry::join() {
    if (!sampler.joinable())
        return;
    {
        std::lock_guard lock(mutex);
        stop = true;
    }
    cv.notify_one();
    sampler.join();
}
Telemetry::~Telemetry() {
    join();
#ifdef POC_NVML
    if (ready)
        nvmlShutdown();
#endif
}

void Telemetry::poll() {
#if defined(POC_NVML) && defined(NVML_FI_DEV_NVLINK_THROUGHPUT_DATA_TX)
    for (int i = 0; i < 2; ++i) {
        if (!devices[i])
            continue;
        nvmlFieldValue_t v[4]{};
        v[0].fieldId = NVML_FI_DEV_NVLINK_THROUGHPUT_DATA_TX;
        v[1].fieldId = NVML_FI_DEV_NVLINK_THROUGHPUT_DATA_RX;
        v[0].scopeId = v[1].scopeId = UINT_MAX;
        int count = 2;
#ifdef NVML_FI_DEV_PCIE_COUNT_TX_BYTES
        v[2].fieldId = NVML_FI_DEV_PCIE_COUNT_TX_BYTES;
        v[3].fieldId = NVML_FI_DEV_PCIE_COUNT_RX_BYTES;
        count = 4;
#endif
        bool ok = nvmlDeviceGetFieldValues(static_cast<nvmlDevice_t>(devices[i]), count, v) == NVML_SUCCESS;
        for (int j = 0; j < count; ++j) {
            auto& f = fields[i][j];
            double value = NAN;
            if (ok && v[j].nvmlReturn == NVML_SUCCESS) {
                switch (v[j].valueType) {
                case NVML_VALUE_TYPE_UNSIGNED_LONG_LONG:
                    value = double(v[j].value.ullVal);
                    break;
                case NVML_VALUE_TYPE_UNSIGNED_INT:
                    value = v[j].value.uiVal;
                    break;
                case NVML_VALUE_TYPE_UNSIGNED_LONG:
                    value = double(v[j].value.ulVal);
                    break;
                default:
                    break;
                }
            }
            if (!polls)
                f.total = std::isfinite(value) ? 0 : NAN;
            else {
                double delta = value - f.previous;
                if (delta < 0 && v[j].valueType == NVML_VALUE_TYPE_UNSIGNED_INT)
                    delta += double(UINT32_MAX) + 1;
                f.total += delta >= 0 ? delta : NAN;
            }
            f.previous = value;
        }
    }
    ++polls;
#endif
}
void Telemetry::finish(Report& report) {
    join();
    if (!polls)
        return;
    poll();
    constexpr std::array names{"nvlink_tx_kib", "nvlink_rx_kib", "pcie_tx_bytes", "pcie_rx_bytes"};
    for (int i = 0; i < 2; ++i)
        for (unsigned j = 0; j < names.size(); ++j)
            report.scalar(std::string(i ? "a_" : "b_") + names[j], fields[i][j].total);
    report.scalar("nvml_polls", polls);
}
