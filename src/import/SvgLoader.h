#pragma once
#include "CurveResolution.h"
#include "RawPolygon2D.h"

#include <filesystem>

namespace chisel::io {

struct SvgOptions {
    double dpi = 72.0;   // for a page size without a unit
    bool center = false; // moves the middle of the drawing to the origin
    CurveResolution resolution;
};

// Reads the shapes of an SVG file: rect, circle, ellipse, polygon, polyline, line and
// path, also in groups and nested <svg>s, and those that a <use> refers to. The result
// is their union, in millimetres, so its outlines never overlap.
//
// The page's bottom left corner is at the origin, with y pointing up. A viewBox is
// scaled to the page's width and height. Without one, a unit is a millimetre, as in
// OpenSCAD 2021.01.
//
// Closed shapes are filled, whatever their style says: outlines for a laser cutter are
// drawn without a fill. The rule is even-odd, unless the file asks for "nonzero". Lines,
// and open paths that have no fill or no area, are drawn with their stroke's width. An
// open path with a fill is closed.
//
// Text, images, clipping paths and masks aren't supported, and are listed in a warning.
// Hidden elements are left out. A file without any shape is an error.
RawPolygon2D loadSvgPaths(const std::filesystem::path& path, const SvgOptions& options = {});

} // namespace chisel::io
