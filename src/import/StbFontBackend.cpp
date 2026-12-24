#include "StbFontBackend.h"

#include "util/PathUtf8.h"
#include "util/Utf8.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <string_view>
#include <utility>

namespace chisel::io {

namespace {

void flattenQuadratic(glm::vec2 p0, glm::vec2 c, glm::vec2 p1, int segments,
                      std::vector<glm::vec2>& out) {
    for (int i = 1; i <= segments; ++i) {
        float t = static_cast<float>(i) / static_cast<float>(segments);
        float mt = 1.0f - t;
        out.push_back(mt * mt * p0 + 2.0f * mt * t * c + t * t * p1);
    }
}

void flattenCubic(glm::vec2 p0, glm::vec2 c1, glm::vec2 c2, glm::vec2 p1, int segments,
                  std::vector<glm::vec2>& out) {
    for (int i = 1; i <= segments; ++i) {
        float t = static_cast<float>(i) / static_cast<float>(segments);
        float mt = 1.0f - t;
        out.push_back(mt * mt * mt * p0 + 3.0f * mt * mt * t * c1 + 3.0f * mt * t * t * c2 +
                      t * t * t * p1);
    }
}

// A big-endian number from the font file, or 0 beyond its end.
unsigned readU16(const std::vector<unsigned char>& data, std::size_t at) {
    return at + 1 < data.size() ? static_cast<unsigned>(data[at] << 8 | data[at + 1]) : 0u;
}

struct TableRange {
    std::size_t offset = 0;
    std::size_t length = 0;
};

// Entry i of the font's table directory, which begins at `fontStart`.
TableRange tableAt(const std::vector<unsigned char>& data, std::size_t fontStart, std::size_t i) {
    auto readU32 = [&](std::size_t at) {
        return static_cast<std::size_t>(readU16(data, at)) << 16 | readU16(data, at + 2);
    };
    const std::size_t entry = fontStart + 12 + 16 * i;
    return {readU32(entry + 8), readU32(entry + 12)};
}

// An empty range at the end of the file, where only zeros can be read, if there's
// no such table.
TableRange findTable(const std::vector<unsigned char>& data, int fontStart, std::string_view tag) {
    const auto start = static_cast<std::size_t>(fontStart);
    const std::size_t count = readU16(data, start + 4);
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t entry = start + 12 + 16 * i;
        if (entry + 16 <= data.size() &&
            std::equal(tag.begin(), tag.end(), data.begin() + static_cast<std::ptrdiff_t>(entry)))
            return tableAt(data, start, i);
    }
    return {data.size(), 0};
}

// Whether the file is long enough for all of the font's tables. stb_truetype
// doesn't check, and would read past the end of a truncated file.
bool hasAllTables(const std::vector<unsigned char>& data, int fontStart) {
    const auto start = static_cast<std::size_t>(fontStart);
    const std::size_t count = readU16(data, start + 4);
    if (start + 12 + 16 * count > data.size())
        return false;
    for (std::size_t i = 0; i < count; ++i) {
        const TableRange table = tableAt(data, start, i);
        if (table.offset > data.size() || table.length > data.size() - table.offset)
            return false;
    }
    return true;
}

// stb_truetype only accepts fonts with a Unicode character map. Symbol fonts such
// as MarVoSym have another kind instead: this finds that one, and does the rest of
// what stbtt_InitFont() skipped. False if the font has none, or if there was some
// other reason to refuse it.
bool useSymbolMap(LoadedFont& font) {
    // Set just before stbtt_InitFont() looks for a map, once all else is in order.
    if (font.info.svg != -1 || font.info.index_map != 0)
        return false;

    const auto& data = font.fileData;
    const TableRange cmap = findTable(data, font.info.fontstart, "cmap");
    const std::size_t count = readU16(data, cmap.offset + 2);
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t record = cmap.offset + 4 + 8 * i;
        if (readU16(data, record) != STBTT_PLATFORM_ID_MICROSOFT ||
            readU16(data, record + 2) != STBTT_MS_EID_SYMBOL)
            continue;
        const std::size_t map = static_cast<std::size_t>(readU16(data, record + 4)) << 16 |
                                readU16(data, record + 6);
        // The usual format, which has its own length
        if (map >= cmap.length || readU16(data, cmap.offset + map) != 4 ||
            readU16(data, cmap.offset + map + 2) > cmap.length - map)
            continue;
        font.info.index_map = static_cast<int>(cmap.offset + map);
        font.info.indexToLocFormat =
            static_cast<int>(readU16(data, static_cast<std::size_t>(font.info.head) + 50));
        font.isSymbolFont = true;
        return true;
    }
    return false;
}

} // namespace

LoadedFont loadFont(const std::filesystem::path& path, std::string& error) {
    LoadedFont out;

    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) {
        error = "Cannot open file: " + chisel::util::pathToUtf8(path);
        return out;
    }
    auto size = f.tellg();
    if (size <= 0) {
        error = "Font file is empty: " + chisel::util::pathToUtf8(path);
        return out;
    }
    f.seekg(0);
    out.fileData.resize(static_cast<size_t>(size));
    if (!f.read(reinterpret_cast<char*>(out.fileData.data()), size)) {
        error = "Failed to read file: " + chisel::util::pathToUtf8(path);
        out.fileData.clear();
        return out;
    }

    // Enough for the headers that are read before the tables can be checked.
    constexpr std::size_t kMinSize = 16;
    const int offset =
        out.fileData.size() < kMinSize ? -1 : stbtt_GetFontOffsetForIndex(out.fileData.data(), 0);
    if (offset < 0 || !hasAllTables(out.fileData, offset) ||
        (!stbtt_InitFont(&out.info, out.fileData.data(), offset) && !useSymbolMap(out))) {
        error = "Not a recognized TrueType/OpenType font: " + chisel::util::pathToUtf8(path);
        out.fileData.clear();
        return out;
    }

    out.valid = true;
    return out;
}

std::vector<FontName> fontNames(const LoadedFont& font) {
    const auto& data = font.fileData;
    const TableRange table = findTable(data, font.info.fontstart, "name");
    const std::size_t count = readU16(data, table.offset + 2);
    const std::size_t strings = table.offset + readU16(data, table.offset + 4);

    // stbtt_GetFontNameString() would do this, but without checking any bounds.
    auto read = [&](unsigned nameId) {
        std::string macName;
        for (std::size_t i = 0; i < count; ++i) {
            const std::size_t record = table.offset + 6 + 12 * i;
            const unsigned platform = readU16(data, record);
            const unsigned encoding = readU16(data, record + 2);
            const unsigned language = readU16(data, record + 4);
            const std::size_t length = readU16(data, record + 8);
            const std::size_t start = strings + readU16(data, record + 10);
            if (readU16(data, record + 6) != nameId || start + length > data.size())
                continue;

            // The English names: UTF-16 (big-endian) for Windows, and plain ASCII
            // for the Mac.
            if (platform == STBTT_PLATFORM_ID_MICROSOFT && encoding == STBTT_MS_EID_UNICODE_BMP &&
                language == STBTT_MS_LANG_ENGLISH) {
                std::string out;
                for (std::size_t c = start; c + 1 < start + length; c += 2) {
                    uint32_t codepoint = readU16(data, c);
                    if (codepoint >= 0xD800 && codepoint < 0xDC00 && c + 3 < start + length) {
                        c += 2;
                        codepoint =
                            0x10000 + ((codepoint - 0xD800) << 10) + (readU16(data, c) & 0x3FF);
                    }
                    out += chisel::util::encodeUtf8(codepoint);
                }
                return out;
            }
            if (platform == STBTT_PLATFORM_ID_MAC && encoding == STBTT_MAC_EID_ROMAN &&
                language == STBTT_MAC_LANG_ENGLISH)
                macName.assign(data.begin() + static_cast<std::ptrdiff_t>(start),
                               data.begin() + static_cast<std::ptrdiff_t>(start + length));
        }
        return macName;
    };

    std::vector<FontName> names;
    for (const auto& [familyId, styleId] : {std::pair{1u, 2u}, std::pair{16u, 17u}}) {
        FontName name{read(familyId), read(styleId)};
        if (!name.family.empty())
            names.push_back(std::move(name));
    }
    return names;
}

int unitsPerEm(const LoadedFont& font) {
    float scale = stbtt_ScaleForMappingEmToPixels(&font.info, 1.0f);
    return scale > 0.0f ? static_cast<int>(std::round(1.0f / scale)) : 1000;
}

uint32_t glyphIndexForCodepoint(const LoadedFont& font, uint32_t codepoint) {
    int glyph = stbtt_FindGlyphIndex(&font.info, static_cast<int>(codepoint));
    // Some symbol fonts, e.g. Wingdings, have their first 256 characters in the
    // private use area.
    if (glyph == 0 && font.isSymbolFont && codepoint < 0x100)
        glyph = stbtt_FindGlyphIndex(&font.info, static_cast<int>(0xF000 + codepoint));
    return static_cast<uint32_t>(glyph);
}

GlyphOutline glyphOutline(const LoadedFont& font, uint32_t glyphIndex, int segmentsPerCurve) {
    GlyphOutline out;

    stbtt_vertex* verts = nullptr;
    int numVerts = stbtt_GetGlyphShape(&font.info, static_cast<int>(glyphIndex), &verts);
    if (numVerts <= 0 || !verts)
        return out;

    GlyphContour current;
    glm::vec2 pen{0.0f, 0.0f};

    for (int i = 0; i < numVerts; ++i) {
        const stbtt_vertex& v = verts[i];
        glm::vec2 to{static_cast<float>(v.x), static_cast<float>(v.y)};
        switch (v.type) {
        case STBTT_vmove:
            if (!current.empty())
                out.contours.push_back(std::move(current));
            current.clear();
            current.push_back(to);
            pen = to;
            break;
        case STBTT_vline:
            current.push_back(to);
            pen = to;
            break;
        case STBTT_vcurve: {
            glm::vec2 ctrl{static_cast<float>(v.cx), static_cast<float>(v.cy)};
            flattenQuadratic(pen, ctrl, to, segmentsPerCurve, current);
            pen = to;
            break;
        }
        case STBTT_vcubic: {
            glm::vec2 c1{static_cast<float>(v.cx), static_cast<float>(v.cy)};
            glm::vec2 c2{static_cast<float>(v.cx1), static_cast<float>(v.cy1)};
            flattenCubic(pen, c1, c2, to, segmentsPerCurve, current);
            pen = to;
            break;
        }
        default:
            break;
        }
    }
    if (!current.empty())
        out.contours.push_back(std::move(current));

    stbtt_FreeShape(&font.info, verts);
    return out;
}

GlyphExtent glyphExtent(const LoadedFont& font, uint32_t glyphIndex) {
    GlyphExtent e;
    stbtt_GetGlyphBox(&font.info, static_cast<int>(glyphIndex), nullptr, &e.bottom, nullptr,
                      &e.top);
    return e;
}

int glyphAdvanceWidth(const LoadedFont& font, uint32_t glyphIndex) {
    int advance = 0, lsb = 0;
    stbtt_GetGlyphHMetrics(&font.info, static_cast<int>(glyphIndex), &advance, &lsb);
    return advance;
}

int glyphKernAdvance(const LoadedFont& font, uint32_t glyphIndex1, uint32_t glyphIndex2) {
    return stbtt_GetGlyphKernAdvance(&font.info, static_cast<int>(glyphIndex1),
                                     static_cast<int>(glyphIndex2));
}

} // namespace chisel::io
