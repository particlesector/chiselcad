#if defined(__unix__) || defined(__APPLE__)
#include "util/Stack.h"

#include <cstdint>
#include <pthread.h>

namespace chisel::util {

// The lowest address of the calling thread's stack.
static std::uintptr_t stackBottom() {
#ifdef __linux__
    pthread_attr_t attr;
    if (pthread_getattr_np(pthread_self(), &attr) == 0) {
        void* bottom = nullptr;
        std::size_t size = 0;
        const bool known = pthread_attr_getstack(&attr, &bottom, &size) == 0;
        pthread_attr_destroy(&attr);
        if (known)
            return reinterpret_cast<std::uintptr_t>(bottom);
    }
#endif
    // Unknown: count on 512 KiB from here, which is what the smallest usual
    // thread stacks have.
    constexpr std::uintptr_t kAssumed = 512 * 1024;
    return reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0)) - kAssumed;
}

std::size_t stackLeft() {
    thread_local const std::uintptr_t bottom = stackBottom();
    // Not the address of a local variable, which the address sanitizer may have
    // moved to the heap.
    const auto here = reinterpret_cast<std::uintptr_t>(__builtin_frame_address(0));
    return here > bottom ? here - bottom : 0;
}

} // namespace chisel::util
#endif
