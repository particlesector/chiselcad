#pragma once
#include <cstddef>
#include <functional>

namespace chisel::util {

// About how many bytes of stack the calling thread has left. Recursive code can
// stop with an error when that's little, instead of crashing. Cheap enough to ask
// on every call.
std::size_t stackLeft();

// How much stack to run a script with, as it limits how deep the script can recurse. The
// usual 8 MiB, or 1 MiB on Windows, isn't enough for e.g. a list of a few thousand elements.
inline constexpr std::size_t kScriptStackSize = 256 * std::size_t{1024} * 1024;

// Runs `fn` on a thread of its own with that much stack, and waits for it. Whatever it
// throws is thrown here. If there's no such thread to be had, `fn` runs on this one.
void runWithStack(std::size_t bytes, const std::function<void()>& fn);

} // namespace chisel::util
