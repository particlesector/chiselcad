#pragma once
#include <cstddef>
#include <functional>

namespace chisel::util {

// About how many bytes of stack the calling thread has left. Recursive code can
// stop with an error when that's little, instead of crashing. Cheap enough to ask
// on every call.
std::size_t stackLeft();

// Runs `fn` on a thread of its own with that much stack, and waits for it. Whatever it
// throws is thrown here. If there's no such thread to be had, `fn` runs on this one.
void runWithStack(std::size_t bytes, const std::function<void()>& fn);

} // namespace chisel::util
