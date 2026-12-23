#include "NaiveLtrShaper.h"

#include "util/Utf8.h"

namespace chisel::io {

ShapedText shapeLtr(const LoadedFont& font, const std::string& utf8Text, float spacing) {
    ShapedText result;

    uint32_t prevGlyph = 0;
    bool havePrev = false;
    float pen = 0.0f;

    size_t i = 0;
    while (i < utf8Text.size()) {
        uint32_t cp = chisel::util::decodeUtf8At(utf8Text, i);
        uint32_t glyph = glyphIndexForCodepoint(font, cp);

        if (havePrev)
            pen += static_cast<float>(glyphKernAdvance(font, prevGlyph, glyph));

        result.glyphs.push_back({glyph, pen});
        pen += static_cast<float>(glyphAdvanceWidth(font, glyph)) * spacing;

        prevGlyph = glyph;
        havePrev = true;
    }

    result.totalAdvance = pen;
    return result;
}

} // namespace chisel::io
