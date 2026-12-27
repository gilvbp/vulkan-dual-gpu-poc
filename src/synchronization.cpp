#include "synchronization.h"
#include <cmath>

void createSemaphore(const Device& d, Semaphore& sem, bool exportable) {
    VkExportSemaphoreCreateInfo exp{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO, nullptr, syncHandle};
    VkSemaphoreCreateInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, exportable ? &exp : nullptr};
    vkCheck(vkCreateSemaphore(d.vk, &info, nullptr, sem.put(d.vk)), "vkCreateSemaphore binary");
}
void createTimeline(const Device& d, Semaphore& sem) {
    VkExportSemaphoreCreateInfo exp{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO, nullptr, timelineHandle};
    VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, &exp, VK_SEMAPHORE_TYPE_TIMELINE, 0};
    VkSemaphoreCreateInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type};
    vkCheck(vkCreateSemaphore(d.vk, &info, nullptr, sem.put(d.vk)), "vkCreateSemaphore timeline");
}
Fd exportTimeline(const Device& d, VkSemaphore sem) {
    VkSemaphoreGetFdInfoKHR info{VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR, nullptr, sem, timelineHandle};
    int fd = -1;
    vkCheck(d.proc<PFN_vkGetSemaphoreFdKHR>("vkGetSemaphoreFdKHR")(d.vk, &info, &fd),
            "vkGetSemaphoreFdKHR timeline");
    return Fd(fd);
}
void SyncFd::init(const Device& b, const Device& a) {
    createSemaphore(b, signal, true);
    createSemaphore(a, wait);
    getFd = b.proc<PFN_vkGetSemaphoreFdKHR>("vkGetSemaphoreFdKHR");
    importFd = a.proc<PFN_vkImportSemaphoreFdKHR>("vkImportSemaphoreFdKHR");
}
void SyncFd::forward(const Device& b, const Device& a) const {
    // SYNC_FD copies a pending binary signal and resets the exporter.
    // The receiver consumes its temporary payload with exactly one queue wait.
    VkSemaphoreGetFdInfoKHR info{VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR, nullptr, signal, syncHandle};
    int raw = -1;
    vkCheck(getFd(b.vk, &info, &raw), "vkGetSemaphoreFdKHR SYNC_FD pending signal");
    Fd fd(raw);
    VkImportSemaphoreFdInfoKHR imp{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR,
                                   nullptr,
                                   wait,
                                   VK_SEMAPHORE_IMPORT_TEMPORARY_BIT,
                                   syncHandle,
                                   fd.get()};
    vkCheck(importFd(a.vk, &imp), "vkImportSemaphoreFdKHR SYNC_FD temporary");
    fd.release(); // -1 is a valid already-signaled SYNC_FD.
}

void Commands::init(const Device& device) {
    d = &device;
    VkCommandPoolCreateInfo pci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, 0, d->family};
    vkCheck(vkCreateCommandPool(d->vk, &pci, nullptr, pool.put(d->vk)), "vkCreateCommandPool");
    VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool,
                                      VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    vkCheck(vkAllocateCommandBuffers(d->vk, &alloc, &cmd), "vkAllocateCommandBuffers");
    VkFenceCreateInfo fci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    vkCheck(vkCreateFence(d->vk, &fci, nullptr, fence.put(d->vk)), "vkCreateFence");
    validBits = d->gpu.queues[d->family].timestampValidBits;
    if (validBits) {
        VkQueryPoolCreateInfo q{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, nullptr, 0, VK_QUERY_TYPE_TIMESTAMP, 3};
        vkCheck(vkCreateQueryPool(d->vk, &q, nullptr, queries.put(d->vk)), "vkCreateQueryPool");
    }
}
VkCommandBuffer Commands::begin() {
    vkCheck(vkResetCommandPool(d->vk, pool, 0), "vkResetCommandPool");
    VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr,
                                  VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vkCheck(vkBeginCommandBuffer(cmd, &info), "vkBeginCommandBuffer");
    if (validBits)
        vkCmdResetQueryPool(cmd, queries, 0, 3);
    stamp(0);
    return cmd;
}
void Commands::stamp(unsigned i) const {
    if (validBits)
        vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, queries, i);
}
double tickMs(uint64_t start, uint64_t end, unsigned bits, float period) {
    if (!bits || bits > 64)
        return NAN;
    uint64_t mask = UINT64_MAX >> (64 - bits);
    return double((end - start) & mask) * period / 1e6;
}
std::array<double, 2> Commands::times() const {
    if (!validBits)
        return {NAN, NAN};
    uint64_t ticks[3]{};
    vkCheck(
        vkGetQueryPoolResults(d->vk, queries, 0, 3, sizeof(ticks), ticks, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT),
        "vkGetQueryPoolResults after fence");
    auto period = d->gpu.props.limits.timestampPeriod;
    return {tickMs(ticks[0], ticks[1], validBits, period), tickMs(ticks[1], ticks[2], validBits, period)};
}
void Commands::submit(std::span<const SemaphoreOp> waits, SemaphoreOp done) {
    vkCheck(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
    VkCommandBufferSubmitInfo cb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO, nullptr, cmd, 1};
    constexpr auto all = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    std::array<VkSemaphoreSubmitInfo, 2> inputs{};
    for (unsigned i = 0; i < waits.size(); ++i)
        inputs.at(i) = {VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, waits[i].semaphore, waits[i].value, all};
    VkSemaphoreSubmitInfo out{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO, nullptr, done.semaphore, done.value, all};
    VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    submit.commandBufferInfoCount = 1;
    submit.pCommandBufferInfos = &cb;
    submit.waitSemaphoreInfoCount = waits.size();
    submit.pWaitSemaphoreInfos = inputs.data();
    if (done.semaphore) {
        submit.signalSemaphoreInfoCount = 1;
        submit.pSignalSemaphoreInfos = &out;
    }
    VkFence f = fence;
    vkCheck(vkResetFences(d->vk, 1, &f), "vkResetFences");
    vkCheck(vkQueueSubmit2(d->queue, 1, &submit, fence), "vkQueueSubmit2");
}
VkResult Commands::wait() const {
    VkFence f = fence;
    return vkWaitForFences(d->vk, 1, &f, VK_TRUE, 30'000'000'000ull);
}
