#include "TextLoader.h"

#include "NaiveLtrShaper.h"
#include "StbFontBackend.h"

#include <algorithm>
#include <cmath>

namespace chisel::io {

namespace {

// Proportional to the font's own em size, so curve smoothness stays
// consistent across fonts with different unitsPerEm (1000 vs. 2048 are
// both common) rather than looking finer or coarser depending on the font.
float defaultFlatnessFontUnits(int unitsPerEmValue) {
    return static_cast<float>(unitsPerEmValue) / 1000.0f;
}

} // namespace

RawTextOutline loadTextOutline(const std::filesystem::path& fontPath, const std::string& text,
                               double size, const std::string& halign, const std::string& valign,
                               double spacing, double fnOverride) {
    RawTextOutline out;
    if (text.empty())
        return out;

    LoadedFont font = loadFont(fontPath, out.error);
    if (!font.valid)
        return out;

    ShapedText shaped = shapeLtr(font, text, static_cast<float>(spacing));
    if (shaped.glyphs.empty())
        return out;

    int upm = unitsPerEm(font);
    // OpenSCAD sets the font size in points (1/72") but reads the outlines back
    // at 100 dpi. That makes `size` roughly the height of a capital letter,
    // rather than of the em square.
    constexpr double kEmPerSize = 100.0 / 72.0;
    float scale = (upm > 0) ? static_cast<float>(size * kEmPerSize / upm) : 1.0f;
    // Rounded down and at least 3, as for circles. The upper bound keeps the
    // cast defined and the outline to a sane size.
    int fixedSegments =
        (fnOverride > 0.0) ? static_cast<int>(std::clamp(fnOverride, 3.0, 10'000.0)) : 0;
    float flatness = defaultFlatnessFontUnits(upm);

    float textWidth = shaped.totalAdvance * scale;
    float xOffset = 0.0f;
    if (halign == "center")
        xOffset = -textWidth / 2.0f;
    else if (halign == "right")
        xOffset = -textWidth;

    // The vertical extent of this particular text, not of the font. Like in
    // OpenSCAD 2021.01, it always includes the baseline: the bottom of "'" is
    // there, not at the quote's own lower end.
    GlyphExtent extent;
    for (const ShapedGlyph& g : shaped.glyphs) {
        const GlyphExtent e = glyphExtent(font, g.glyphIndex);
        extent.bottom = std::min(extent.bottom, e.bottom);
        extent.top = std::max(extent.top, e.top);
    }
    float yOffset = 0.0f;
    if (valign == "top")
        yOffset = -static_cast<float>(extent.top) * scale;
    else if (valign == "bottom")
        yOffset = -static_cast<float>(extent.bottom) * scale;
    else if (valign == "center")
        yOffset = -static_cast<float>(extent.top + extent.bottom) * 0.5f * scale;
    // "baseline" (default, and any unrecognized value): no shift.

    for (const ShapedGlyph& g : shaped.glyphs) {
        GlyphOutline glyph = glyphOutline(font, g.glyphIndex, flatness, fixedSegments);
        for (const GlyphContour& contour : glyph.contours) {
            if (contour.size() < 3)
                continue; // degenerate — not a fillable contour

            std::vector<int> path;
            path.reserve(contour.size());
            for (const glm::vec2& local : contour) {
                path.push_back(static_cast<int>(out.points.size()));
                out.points.emplace_back((g.penX + local.x) * scale + xOffset,
                                        local.y * scale + yOffset);
            }
            out.paths.push_back(std::move(path));
        }
    }

    return out;
}

} // namespace chisel::io
