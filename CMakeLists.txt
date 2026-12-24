cmake_minimum_required(VERSION 3.20)
project(vulkan_dual_gpu_poc LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Vulkan REQUIRED)
find_package(glfw3 3.4 REQUIRED)
find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(DRM REQUIRED IMPORTED_TARGET libdrm)
option(POC_ENABLE_GBM "Enable the GBM allocator if available" ON)
option(POC_ENABLE_NVML "Sample NVIDIA NVLink and PCIe counters if available" ON)
if(POC_ENABLE_GBM)
  pkg_check_modules(GBM IMPORTED_TARGET gbm>=21.3)
endif()
option(POC_ENABLE_CUDA "Build the cuda-nvlink backend if cuda.h and libcuda are available" ON)
find_program(GLSLC glslc REQUIRED)

foreach(shader fullscreen.vert pattern.frag)
  add_custom_command(OUTPUT ${shader}.inc
    COMMAND ${GLSLC} --target-env=vulkan1.3 -O -mfmt=c
            ${CMAKE_CURRENT_SOURCE_DIR}/shaders/${shader} -o ${shader}.inc
    DEPENDS shaders/${shader} VERBATIM)
endforeach()

add_library(poc_core STATIC
  src/gpu_select.cpp src/device_group.cpp src/capabilities.cpp
  src/benchmark.cpp src/options.cpp src/memory.cpp src/device.cpp src/synchronization.cpp)
target_include_directories(poc_core PUBLIC src)
target_link_libraries(poc_core PUBLIC Vulkan::Vulkan PkgConfig::DRM)
add_executable(vulkan_dual_gpu_poc
  src/main.cpp src/app.cpp src/vk_instance.cpp src/transport.cpp src/cuda_transport.cpp src/round_trip.cpp
  src/device_b_render.cpp src/device_a_present.cpp
  src/telemetry.cpp fullscreen.vert.inc pattern.frag.inc)
set_target_properties(vulkan_dual_gpu_poc PROPERTIES OUTPUT_NAME dual-gpu-poc)
target_include_directories(vulkan_dual_gpu_poc PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(vulkan_dual_gpu_poc PRIVATE poc_core glfw Threads::Threads)
if(POC_ENABLE_GBM AND GBM_FOUND)
  target_compile_definitions(vulkan_dual_gpu_poc PRIVATE POC_GBM)
  target_link_libraries(vulkan_dual_gpu_poc PRIVATE PkgConfig::GBM)
endif()

# Driver API only: cuda.h and the libcuda shipped with the driver. No nvcc or CUDA runtime.
if(POC_ENABLE_CUDA)
  find_path(CUDA_INCLUDE_DIR cuda.h HINTS /opt/cuda/include /usr/local/cuda/include)
  find_library(CUDA_LIBRARY cuda)
endif()
if(POC_ENABLE_CUDA AND CUDA_INCLUDE_DIR AND CUDA_LIBRARY)
  message(STATUS "cuda-nvlink backend enabled: ${CUDA_LIBRARY}")
  target_include_directories(vulkan_dual_gpu_poc SYSTEM PRIVATE ${CUDA_INCLUDE_DIR})
  target_compile_definitions(vulkan_dual_gpu_poc PRIVATE POC_CUDA)
  target_link_libraries(vulkan_dual_gpu_poc PRIVATE ${CUDA_LIBRARY})
else()
  message(STATUS "cuda-nvlink backend disabled")
endif()

# Management API only. No CUDA runtime, toolkit or compiler required.
if(POC_ENABLE_NVML)
  find_path(NVML_INCLUDE_DIR nvml.h HINTS /opt/cuda/targets/x86_64-linux/include)
  find_library(NVML_LIBRARY nvidia-ml)
endif()
if(POC_ENABLE_NVML AND NVML_INCLUDE_DIR AND NVML_LIBRARY)
  message(STATUS "NVML counters enabled: ${NVML_LIBRARY}")
  target_include_directories(vulkan_dual_gpu_poc PRIVATE ${NVML_INCLUDE_DIR})
  target_compile_definitions(vulkan_dual_gpu_poc PRIVATE POC_NVML)
  target_link_libraries(vulkan_dual_gpu_poc PRIVATE ${NVML_LIBRARY})
else()
  message(STATUS "NVML counters disabled")
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(poc_core PUBLIC -Wall -Wextra -Wpedantic -Wno-missing-field-initializers)
endif()

include(CTest)
if(BUILD_TESTING)
  add_executable(unit_tests tests/unit_tests.cpp)
  target_link_libraries(unit_tests PRIVATE poc_core)
  add_test(NAME unit_tests COMMAND unit_tests)
  add_executable(transport_tests tests/transport_tests.cpp)
  target_link_libraries(transport_tests PRIVATE poc_core)
  add_test(NAME transport_tests COMMAND transport_tests)
  add_test(NAME cli_help COMMAND vulkan_dual_gpu_poc --help)
endif()
