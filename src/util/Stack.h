#pragma once
#include <cstddef>

namespace chisel::util {

// About how many bytes of stack the calling thread has left. Recursive code can
// stop with an error when that's little, instead of crashing. Cheap enough to ask
// on every call.
std::size_t stackLeft();

} // namespace chisel::util
