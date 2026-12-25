#pragma once
#include "csg/Resolution.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace chisel::io {

// How finely the loaders of 2D files approximate circles and curves. A $fn decides, as
// for circle() and text(). Without one, imported curves are smoother than $fa and $fs
// ask for by default: their size is only known once the file is loaded.
struct CurveResolution {
    double fn = 0.0;
    double fa = 12.0;
    double fs = 2.0;

    // A file can have thousands of curves.
    static constexpr int kMaxSegments = 1000;

    // The segments of a full circle.
    int perTurn(double r) const {
        const int segments = csg::resolveSegments(r, fn, fa, fs);
        return std::min(fn > 0.0 ? segments : std::max(64, segments), kMaxSegments);
    }

    // The segments of an arc, `sweep` in radians.
    int perArc(double r, double sweep) const {
        const double turns = std::fabs(sweep) / (2.0 * std::numbers::pi);
        // Minus a little, so that rounding errors don't add a segment to e.g. half a turn.
        const double segments = std::ceil(perTurn(r) * turns - 1e-6);
        // The first comparison is also false if the file's numbers were so large that this
        // isn't a number.
        return segments >= 1.0 ? static_cast<int>(std::min<double>(segments, kMaxSegments)) : 1;
    }

    // The segments of one Bezier curve.
    int perCurve() const {
        return fn > 0.0 ? std::min(csg::resolveSegments(0.0, fn, fa, fs), kMaxSegments) : 20;
    }
};

} // namespace chisel::io
