#include "import/TextLoader.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>

using namespace chisel::io;
using Catch::Approx;

#ifndef CHISELCAD_TEST_FIXTURE_DIR
#error "CHISELCAD_TEST_FIXTURE_DIR must be defined by the build (see CMakeLists.txt)"
#endif
#ifndef CHISELCAD_RESOURCE_DIR
#error "CHISELCAD_RESOURCE_DIR must be defined by the build (see CMakeLists.txt)"
#endif

static std::filesystem::path fixture(const std::string& relPath) {
    return std::filesystem::path(CHISELCAD_TEST_FIXTURE_DIR) / relPath;
}

// The real bundled default font (resources/fonts/Roboto-Regular.ttf) — used
// directly rather than duplicated into tests/fixtures/, since it's already
// checked into the repo and this exercises the actual shipped asset.
static std::filesystem::path defaultFont() {
    return std::filesystem::path(CHISELCAD_RESOURCE_DIR) / "fonts" / "Roboto-Regular.ttf";
}

struct BBox {
    float minX = std::numeric_limits<float>::infinity();
    float maxX = -std::numeric_limits<float>::infinity();
    float minY = std::numeric_limits<float>::infinity();
    float maxY = -std::numeric_limits<float>::infinity();
};

static BBox bounds(const RawTextOutline& o) {
    BBox b;
    for (const auto& p : o.points) {
        b.minX = std::min(b.minX, p.x);
        b.maxX = std::max(b.maxX, p.x);
        b.minY = std::min(b.minY, p.y);
        b.maxY = std::max(b.maxY, p.y);
    }
    return b;
}

TEST_CASE("TextLoader:empty string yields no geometry and no error", "[text-loader][tier-e]") {
    auto out = loadTextOutline(defaultFont(), "", 10.0, "left", "baseline", 1.0, 4);
    REQUIRE(out.error.empty());
    REQUIRE(out.points.empty());
    REQUIRE(out.paths.empty());
}

TEST_CASE("TextLoader:a single glyph produces at least one closed contour",
          "[text-loader][tier-e]") {
    auto out = loadTextOutline(defaultFont(), "A", 10.0, "left", "baseline", 1.0, 4);
    REQUIRE(out.error.empty());
    REQUIRE_FALSE(out.paths.empty());
    for (const auto& path : out.paths)
        REQUIRE(path.size() >= 3);
}

TEST_CASE("TextLoader:a glyph with a hole (O) produces multiple contours",
          "[text-loader][tier-e]") {
    // "O" has an outer contour and an inner counter — EvenOdd fill (see
    // PrimitiveGen.cpp) turns the nesting into a hole automatically.
    auto out = loadTextOutline(defaultFont(), "O", 10.0, "left", "baseline", 1.0, 4);
    REQUIRE(out.error.empty());
    REQUIRE(out.paths.size() >= 2);
}

TEST_CASE("TextLoader:missing font file reports an error, not a crash", "[text-loader][tier-e]") {
    auto out =
        loadTextOutline(fixture("text/does_not_exist.ttf"), "hi", 10.0, "left", "baseline", 1.0, 4);
    REQUIRE_FALSE(out.error.empty());
    REQUIRE(out.points.empty());
}

TEST_CASE("TextLoader:a non-font file reports an error, not a crash", "[text-loader][tier-e]") {
    auto out =
        loadTextOutline(fixture("text/not_a_font.ttf"), "hi", 10.0, "left", "baseline", 1.0, 4);
    REQUIRE_FALSE(out.error.empty());
    REQUIRE(out.points.empty());
}

TEST_CASE("TextLoader:size scales the outline proportionally", "[text-loader][tier-e]") {
    auto small = loadTextOutline(defaultFont(), "A", 10.0, "left", "baseline", 1.0, 4);
    auto big = loadTextOutline(defaultFont(), "A", 20.0, "left", "baseline", 1.0, 4);
    REQUIRE(small.error.empty());
    REQUIRE(big.error.empty());

    BBox bs = bounds(small), bb = bounds(big);
    REQUIRE((bb.maxY - bb.minY) == Approx((bs.maxY - bs.minY) * 2.0f).epsilon(0.01));
}

TEST_CASE("TextLoader:halign left/center/right shift by exact half/full advance width",
          "[text-loader][tier-e]") {
    auto left = loadTextOutline(defaultFont(), "AB", 10.0, "left", "baseline", 1.0, 4);
    auto center = loadTextOutline(defaultFont(), "AB", 10.0, "center", "baseline", 1.0, 4);
    auto right = loadTextOutline(defaultFont(), "AB", 10.0, "right", "baseline", 1.0, 4);
    REQUIRE(left.error.empty());
    REQUIRE(center.error.empty());
    REQUIRE(right.error.empty());

    BBox bl = bounds(left), bc = bounds(center), br = bounds(right);

    // halign shifts the whole run horizontally without changing its shape
    // (the offset is derived from the shaped run's total advance width,
    // not the glyphs' own tight ink bbox, so a fixed small margin against
    // ink-bbox width would be the wrong comparison — instead check shape
    // is preserved and that center's shift is exactly half of right's).
    REQUIRE((bc.maxX - bc.minX) == Approx(bl.maxX - bl.minX).margin(0.01f));
    REQUIRE((br.maxX - br.minX) == Approx(bl.maxX - bl.minX).margin(0.01f));
    float centerShift = bl.minX - bc.minX;
    float rightShift = bl.minX - br.minX;
    REQUIRE(centerShift > 0.0f);
    REQUIRE(centerShift == Approx(rightShift / 2.0f).margin(0.01f));
}

TEST_CASE("TextLoader:size is roughly the height of a capital letter", "[text-loader][issue141]") {
    // The bounding box in OpenSCAD 2021.01, with the same font.
    auto out = loadTextOutline(defaultFont(), "H", 10.0, "left", "baseline", 1.0, 4);
    REQUIRE(out.error.empty());
    BBox b = bounds(out);
    CHECK(b.minX == Approx(1.146).margin(0.002));
    CHECK(b.maxX == Approx(8.734).margin(0.002));
    CHECK(b.minY == Approx(0.0).margin(0.002));
    CHECK(b.maxY == Approx(9.873).margin(0.002));
}

TEST_CASE("TextLoader:valign uses the extent of the text", "[text-loader][issue141]") {
    // "x" has no ascender or descender, "Hxg" has both.
    for (const char* text : {"x", "Hxg"}) {
        INFO(text);
        auto at = [&](const char* valign) {
            auto out = loadTextOutline(defaultFont(), text, 10.0, "left", valign, 1.0, 4);
            REQUIRE(out.error.empty());
            return bounds(out);
        };
        const BBox base = at("baseline");
        const float height = base.maxY - base.minY;
        CHECK(at("top").maxY == Approx(0.0).margin(0.01));
        CHECK(at("top").minY == Approx(-height).margin(0.01));
        CHECK(at("center").maxY == Approx(height / 2).margin(0.01));
        CHECK(at("center").minY == Approx(-height / 2).margin(0.01));
        CHECK(at("bottom").minY == Approx(0.0).margin(0.01));
        CHECK(at("bottom").maxY == Approx(height).margin(0.01));
    }
    // The extent always includes the baseline.
    auto minY = [](const char* text, const char* valign) {
        return bounds(loadTextOutline(defaultFont(), text, 10.0, "left", valign, 1.0, 4)).minY;
    };
    CHECK(minY("'", "bottom") == Approx(minY("'", "baseline")));
    CHECK(minY("_", "top") == Approx(minY("_", "baseline")));
    CHECK(minY("_", "bottom") == Approx(0.0).margin(0.01));
    auto blank = loadTextOutline(defaultFont(), " ", 10.0, "left", "top", 1.0, 4);
    CHECK(blank.error.empty());
    CHECK(blank.points.empty());
}

TEST_CASE("TextLoader:spacing widens the advance between glyphs", "[text-loader][tier-e]") {
    auto normal = loadTextOutline(defaultFont(), "AB", 10.0, "left", "baseline", 1.0, 4);
    auto wide = loadTextOutline(defaultFont(), "AB", 10.0, "left", "baseline", 2.0, 4);
    REQUIRE(normal.error.empty());
    REQUIRE(wide.error.empty());

    BBox bn = bounds(normal), bw = bounds(wide);
    REQUIRE((bw.maxX - bw.minX) > (bn.maxX - bn.minX));
}

TEST_CASE("TextLoader:splits each curve into the given number of segments",
          "[text-loader][issue140]") {
    // "O" has 32 curves, and 6 points that aren't the result of splitting one.
    for (int segments : {2, 3, 13}) {
        auto out = loadTextOutline(defaultFont(), "O", 10.0, "left", "baseline", 1.0, segments);
        REQUIRE(out.error.empty());
        CHECK(out.points.size() == static_cast<std::size_t>(32 * segments + 6));
    }
}

// ---------------------------------------------------------------------------
// Symbol fonts (#156)
// ---------------------------------------------------------------------------
// fonts/regular.ttf with its character map marked as a symbol one, and its "A" at
// another character.
static std::filesystem::path symbolFont(unsigned a) {
    std::ifstream in(fixture("fonts/regular.ttf"), std::ios::binary);
    std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto get = [&](std::size_t at) {
        return static_cast<unsigned>(static_cast<unsigned char>(data.at(at)) << 8 |
                                     static_cast<unsigned char>(data.at(at + 1)));
    };
    auto put = [&](std::size_t at, unsigned v) {
        data.at(at) = static_cast<char>(v >> 8 & 0xFF);
        data.at(at + 1) = static_cast<char>(v & 0xFF);
    };
    const std::size_t entry = data.find("cmap");
    const std::size_t cmap = get(entry + 8) << 16 | get(entry + 10);
    for (std::size_t record = cmap + 4; record < cmap + 4 + 8 * get(cmap + 2); record += 8) {
        put(record, 3);     // Windows
        put(record + 2, 0); // symbol
        const std::size_t map = cmap + get(record + 6);
        REQUIRE(get(map) == 4);
        const std::size_t segments = get(map + 6) / 2;
        const std::size_t endCode = map + 14;
        const std::size_t startCode = endCode + 2 * segments + 2;
        const std::size_t delta = startCode + 2 * segments;
        for (std::size_t s = 0; s < segments; ++s)
            if (get(startCode + 2 * s) == 'A' && get(endCode + 2 * s) == 'A') {
                put(delta + 2 * s, get(delta + 2 * s) + 'A' - a);
                put(startCode + 2 * s, a);
                put(endCode + 2 * s, a);
            }
    }
    const auto path = std::filesystem::temp_directory_path() / "chiselcad_symbol_font.ttf";
    std::ofstream(path, std::ios::binary)
        .write(data.data(), static_cast<std::streamsize>(data.size()));
    return path;
}

TEST_CASE("TextLoader:symbol fonts can be used", "[text-loader][issue156]") {
    const auto expected =
        loadTextOutline(fixture("fonts/regular.ttf"), "A", 10.0, "left", "baseline", 1.0, 4);
    REQUIRE_FALSE(expected.points.empty());

    for (const unsigned a : {0x41u, 0xF041u}) {
        INFO(a);
        const auto path = symbolFont(a);
        const auto out = loadTextOutline(path, "A", 10.0, "left", "baseline", 1.0, 4);
        CHECK(out.error.empty());
        CHECK(out.points == expected.points);
        std::filesystem::remove(path);
    }
    // Also with the character's own code
    const auto path = symbolFont(0xF041);
    CHECK(loadTextOutline(path, "\xEF\x81\x81", 10.0, "left", "baseline", 1.0, 4).points ==
          expected.points);
    std::filesystem::remove(path);
}
