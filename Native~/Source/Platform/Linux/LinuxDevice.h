#pragma once

#include "../AudioDevice.h"

#include <functional>
#include <memory>

namespace una {

std::unique_ptr<AudioDevice> CreateAlsaDevice();
#if defined(UNA_HAVE_PIPEWIRE)
std::unique_ptr<AudioDevice> CreatePipeWireDevice(std::function<void()> onLost = nullptr);
#endif

} // namespace una
