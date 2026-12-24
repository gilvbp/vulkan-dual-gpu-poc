#pragma once
#include "benchmark.h"
#include "device.h"

// Models frame generation on a second GPU. The game GPU renders one frame and sends it, the other GPU
// produces `generated` stand-in frames, and they return to the game GPU. No interpolation is performed.
void roundTrip(const Device& game, const Device& worker, unsigned generated, const Options&, Report&);
