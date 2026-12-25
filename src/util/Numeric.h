#pragma once
#include <concepts>
#include <limits>

namespace chisel::util {

// Converts a number to an integer type, rounding towards 0. One that is too large or
// too small becomes the largest or smallest value, and NaN becomes 0; a plain cast is
// undefined behaviour for all of these.
template <std::integral Int>
constexpr Int saturate(double v) {
    using Limits = std::numeric_limits<Int>;
    // The maximum may not be a double. It's rounded up then, and so excluded by >=.
    if (v >= static_cast<double>(Limits::max()))
        return Limits::max();
    if (v <= static_cast<double>(Limits::min()))
        return Limits::min();
    return v == v ? static_cast<Int>(v) : Int{0};
}

} // namespace chisel::util
