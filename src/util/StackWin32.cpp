#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "util/Stack.h"

#include <cstdint>
#include <intrin.h>
#include <windows.h>

namespace chisel::util {

std::size_t stackLeft() {
    thread_local const std::uintptr_t bottom = [] {
        ULONG_PTR low = 0;
        ULONG_PTR high = 0;
        GetCurrentThreadStackLimits(&low, &high);
        return static_cast<std::uintptr_t>(low);
    }();
    const auto here = reinterpret_cast<std::uintptr_t>(_AddressOfReturnAddress());
    return here > bottom ? here - bottom : 0;
}

} // namespace chisel::util
#endif
