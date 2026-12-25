#pragma once
#include "CurveResolution.h"
#include "RawPolygon2D.h"

#include <filesystem>
#include <memory>
#include <optional>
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
// Entities on layer "0" of a block are on the layer of the INSERT.
struct DxfOptions {
    std::string layer{}; // reads only this layer, if not empty
    CurveResolution resolution{};
    // The point of the drawing that becomes the origin, and the factor for all lengths.
    glm::dvec2 origin{0.0};
    double scale = 1.0;
};

RawPolygon2D loadDxfPaths(const std::filesystem::path& path, const DxfOptions& options = {});

// A DXF file that was read once, for any number of questions about it.
class DxfDrawing {
  public:
    explicit DxfDrawing(const std::filesystem::path& path);

    // Why the file couldn't be read. Empty if it could.
    const std::string& error() const { return m_error; }

    RawPolygon2D outlines(const DxfOptions& options) const;

    // What dxf_dim() and dxf_cross() return: a value, or why there's none.
    template <typename T>
    struct Result {
        std::optional<T> value;
        std::string error;
    };

    // The value of the first dimension whose text is `name`, or of the first one at all if
    // that's empty: a length, or an angle in degrees.
    Result<double> dimension(const std::string& name, const DxfOptions& options) const;

    // Where two lines cross: the first pair that does. If there are just two lines, they
    // may also be too short to reach the point.
    Result<glm::dvec2> cross(const DxfOptions& options) const;

  private:
    struct Data;
    std::shared_ptr<const Data> m_data;
    std::string m_error;
};

} // namespace chisel::io
