#pragma once
#include "options.h"
#include <atomic>

struct GLFWwindow;
class Session {
    bool glfw = false;
    VkDebugUtilsMessengerEXT log{};

  public:
    VkInstance instance{};
    GLFWwindow* window{};
    VkSurfaceKHR surface{};
    std::atomic<unsigned> errors{};
    Session() = default;
    Session(const Session&) = delete;
    void init(const Options&);
    ~Session();
};
