#pragma once
#include <cmath>
#include <limits>

// ---------------------------------------------------------------------------
// Trigonometry in degrees, exact wherever OpenSCAD's is: sin(30) is 0.5 and
// cos(90) is 0, which converting to radians first can't give. The steps are the
// same as OpenSCAD's, so that every other result is too.
// ---------------------------------------------------------------------------
namespace chisel::lang {

namespace detail {
inline constexpr double kPi = 3.14159265358979323846;
inline constexpr double kSqrt1_2 = 0.70710678118654752440; // sin(45)
inline constexpr double kSqrt3_4 = 0.86602540378443864676; // sin(60)
inline constexpr double kSqrt1_3 = 0.57735026918962576451; // tan(30)
inline constexpr double kSqrt3 = 1.73205080756887729353;   // tan(60)

inline double toRadians(double deg) {
    return deg * (kPi / 180.0);
}
inline double toDegrees(double rad) {
    return rad * (180.0 / kPi);
}

// Moves x into [0, period). Infinity and NaN give NaN, and so does an angle that
// is so large that a double can't tell its degrees apart.
inline double reduce(double x, double period) {
    constexpr double kLimit = 360.0 * 4503599627370496.0; // 2^52 turns
    if (!(std::abs(x) < kLimit))
        return std::numeric_limits<double>::quiet_NaN();
    return x >= 0.0 && x < period ? x : x - period * std::floor(x / period);
}
} // namespace detail

inline double sinDegrees(double x) {
    x = detail::reduce(x, 360.0);
    const bool negate = x >= 180.0;
    if (negate)
        x -= 180.0;
    if (x > 90.0)
        x = 180.0 - x;

    double result;
    if (x == 30.0)
        result = 0.5;
    else if (x == 45.0)
        result = detail::kSqrt1_2;
    else if (x == 60.0)
        result = detail::kSqrt3_4;
    else if (x < 45.0)
        result = std::sin(detail::toRadians(x));
    else
        result = std::cos(detail::toRadians(90.0 - x));
    return negate ? -result : result;
}

inline double cosDegrees(double x) {
    x = detail::reduce(x, 360.0);
    bool negate = x >= 180.0;
    if (negate)
        x -= 180.0;
    if (x > 90.0) {
        x = 180.0 - x;
        negate = !negate;
    }

    double result;
    if (x == 30.0)
        result = detail::kSqrt3_4;
    else if (x == 45.0)
        result = detail::kSqrt1_2;
    else if (x == 60.0)
        result = 0.5;
    else if (x > 45.0)
        result = std::sin(detail::toRadians(90.0 - x));
    else
        result = std::cos(detail::toRadians(x));
    return negate ? -result : result;
}

inline double tanDegrees(double x) {
    // Which half turn x is in decides the sign of tan(90)'s infinity.
    const bool isOddHalfTurn = std::fmod(std::floor(x / 180.0), 2.0) != 0.0;
    x = detail::reduce(x, 180.0);
    const bool negate = x > 90.0;
    if (negate)
        x = 180.0 - x;

    double result;
    if (x == 0.0)
        result = isOddHalfTurn ? -0.0 : 0.0;
    else if (x == 30.0)
        result = detail::kSqrt1_3;
    else if (x == 45.0)
        result = 1.0;
    else if (x == 60.0)
        result = detail::kSqrt3;
    else if (x == 90.0)
        result = isOddHalfTurn ? -std::numeric_limits<double>::infinity()
                               : std::numeric_limits<double>::infinity();
    else
        result = std::tan(detail::toRadians(x));
    return negate ? -result : result;
}

// The inverse functions give a whole number of degrees if its sine, cosine or
// tangent is exactly x.
inline double asinDegrees(double x) {
    const double deg = detail::toDegrees(std::asin(x));
    const double whole = std::round(deg);
    return sinDegrees(whole) == x ? whole : deg;
}

inline double acosDegrees(double x) {
    const double deg = detail::toDegrees(std::acos(x));
    const double whole = std::round(deg);
    return cosDegrees(whole) == x ? whole : deg;
}

inline double atanDegrees(double x) {
    const double deg = detail::toDegrees(std::atan(x));
    const double whole = std::round(deg);
    return tanDegrees(whole) == x ? whole : deg;
}

inline double atan2Degrees(double y, double x) {
    const double deg = detail::toDegrees(std::atan2(y, x));
    const double whole = std::round(deg);
    return std::abs(deg - whole) < 3.0e-14 ? whole : deg;
}

} // namespace chisel::lang
