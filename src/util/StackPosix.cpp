#if defined(__unix__) || defined(__APPLE__)
#include "util/Stack.h"

#include <cstdint>
#include <exception>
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
#elif defined(__APPLE__)
    // The address is that of the other end.
    const pthread_t self = pthread_self();
    return reinterpret_cast<std::uintptr_t>(pthread_get_stackaddr_np(self)) -
           pthread_get_stacksize_np(self);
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

void runWithStack(std::size_t bytes, const std::function<void()>& fn) {
    struct Job {
        const std::function<void()>& fn;
        std::exception_ptr error;
    } job{fn, nullptr};
    const auto run = [](void* arg) -> void* {
        Job& j = *static_cast<Job*>(arg);
        try {
            j.fn();
        } catch (...) {
            j.error = std::current_exception();
        }
        return nullptr;
    };

    pthread_attr_t attr;
    if (pthread_attr_init(&attr) != 0)
        return fn();
    pthread_t thread;
    const bool started = pthread_attr_setstacksize(&attr, bytes) == 0 &&
                         pthread_create(&thread, &attr, run, &job) == 0;
    pthread_attr_destroy(&attr);
    if (!started)
        return fn();
    pthread_join(thread, nullptr);
    if (job.error)
        std::rethrow_exception(job.error);
}

} // namespace chisel::util
#endif
