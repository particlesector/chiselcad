#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include "util/Stack.h"

#include <cstdint>
#include <exception>
#include <intrin.h>
#include <process.h>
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

void runWithStack(std::size_t bytes, const std::function<void()>& fn) {
    struct Job {
        const std::function<void()>& fn;
        std::exception_ptr error;
    } job{fn, nullptr};
    unsigned(__stdcall * run)(void*) = [](void* arg) -> unsigned {
        Job& j = *static_cast<Job*>(arg);
        try {
            j.fn();
        } catch (...) {
            j.error = std::current_exception();
        }
        return 0;
    };

    // Only reserved: the memory is allocated when it's used.
    const auto thread =
        reinterpret_cast<HANDLE>(_beginthreadex(nullptr, static_cast<unsigned>(bytes), run, &job,
                                                STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr));
    if (!thread)
        return fn();
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    if (job.error)
        std::rethrow_exception(job.error);
}

} // namespace chisel::util
#endif
