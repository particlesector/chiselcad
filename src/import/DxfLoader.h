#pragma once
#include "CurveResolution.h"
#include "RawPolygon2D.h"

#include <filesystem>
#include <string>

namespace chisel::io {

// Reads the outlines of an ASCII DXF file: LINE, ARC, CIRCLE, ELLIPSE, LWPOLYLINE and
// POLYLINE entities (with the arcs given by their bulges), also those in blocks that an
// INSERT places.
//
// Lines, arcs and open polylines whose ends meet are joined into outlines. One that
// still isn't closed at the end is closed by a straight line, as in OpenSCAD. An outline
// inside another one is a hole (even-odd rule).
//
// Entities that would add to the outlines but aren't supported, like SPLINE, are listed
// in a warning. A file without any outline is an error.
//
// `layer`, if not empty, selects the entities of one layer. What a block has on layer
// "0" is on the layer of the INSERT.
RawPolygon2D loadDxfPaths(const std::filesystem::path& path, const std::string& layer = "",
                          const CurveResolution& resolution = {});

} // namespace chisel::io
