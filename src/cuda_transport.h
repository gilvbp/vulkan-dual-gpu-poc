#pragma once
#include "transport.h"

// Throws std::runtime_error when built without CUDA or when the copy cannot use NVLink.
std::unique_ptr<IFrameTransport> createCudaTransport(const Device& b, const Device& a, FrameSpec);
