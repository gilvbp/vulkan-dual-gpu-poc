#include "vk_instance.h"
#include "util.h"
#include "gpu_select.h"
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#include <algorithm>
#include <iostream>
#include <cstring>

static VKAPI_ATTR VkBool32 VKAPI_CALL debug(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                            VkDebugUtilsMessageTypeFlagsEXT,
                                            const VkDebugUtilsMessengerCallbackDataEXT* info, void* user) {
    if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
        ++static_cast<Session*>(user)->errors;
    std::cerr << "[validation] " << info->pMessage << "\n";
    return VK_FALSE;
}
void Session::init(const Options& o) {
    uint32_t v = 0;
    vkCheck(vkEnumerateInstanceVersion(&v), "vkEnumerateInstanceVersion");
    std::cout << "Vulkan loader " << version(v) << " headers " << version(VK_HEADER_VERSION_COMPLETE) << " GLFW "
              << glfwGetVersionString() << "\n";
    if (v < VK_API_VERSION_1_3)
        throw std::runtime_error("Vulkan loader 1.3+ required");
    std::vector<const char*> extensions;
    if (o.wsi) {
        glfwSetErrorCallback([](int, const char* msg) { std::cerr << "GLFW: " << msg << "\n"; });
        glfwInitHint(GLFW_PLATFORM, GLFW_PLATFORM_WAYLAND);
        if (!glfwInit())
            throw std::runtime_error("Wayland unavailable, use --headless");
        glfw = true;
        uint32_t n = 0;
        auto names = glfwGetRequiredInstanceExtensions(&n);
        if (!names)
            throw std::runtime_error("Wayland WSI extensions unavailable");
        extensions.assign(names, names + n);
        glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
        glfwWindowHint(GLFW_RESIZABLE, GLFW_FALSE);
        window = glfwCreateWindow(std::min(o.spec.width, 1280u), std::min(o.spec.height, 720u),
                                  "Dual GPU | B -> A | Wayland", nullptr, nullptr);
        if (!window)
            throw std::runtime_error("glfwCreateWindow failed");
    }
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "dual-gpu-poc";
    app.apiVersion = std::min(v, VK_HEADER_VERSION_COMPLETE);
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo = &app;
    const char* layer = "VK_LAYER_KHRONOS_validation";
    VkDebugUtilsMessengerCreateInfoEXT dbg{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    if (o.validation) {
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        ci.enabledLayerCount = 1;
        ci.ppEnabledLayerNames = &layer;
        dbg.messageSeverity =
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        dbg.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                          VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
        dbg.pfnUserCallback = debug;
        dbg.pUserData = this;
        ci.pNext = &dbg;
    }
    ci.enabledExtensionCount = extensions.size();
    ci.ppEnabledExtensionNames = extensions.data();
    vkCheck(vkCreateInstance(&ci, nullptr, &instance), "vkCreateInstance");
    if (o.validation) {
        auto fn = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));
        if (!fn)
            throw std::runtime_error("debug utils not available");
        vkCheck(fn(instance, &dbg, nullptr, &log), "vkCreateDebugUtilsMessengerEXT");
    }
    if (window)
        vkCheck(glfwCreateWindowSurface(instance, window, nullptr, &surface), "glfwCreateWindowSurface");
}
Session::~Session() {
    if (surface)
        vkDestroySurfaceKHR(instance, surface, nullptr);
    if (log)
        reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
            vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"))(instance, log, nullptr);
    if (instance)
        vkDestroyInstance(instance, nullptr);
    if (window)
        glfwDestroyWindow(window);
    if (glfw)
        glfwTerminate();
}
