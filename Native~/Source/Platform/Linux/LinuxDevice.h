#pragma once

#include "../AudioDevice.h"

#include <memory>

namespace una {

std::unique_ptr<AudioDevice> CreateAlsaDevice();
#if defined(UNA_HAVE_PIPEWIRE)
std::unique_ptr<AudioDevice> CreatePipeWireDevice();
#endif

} // namespace una
