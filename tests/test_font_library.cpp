#include "import/FontLibrary.h"

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

using chisel::io::FontLibrary;

// The fonts in fixtures/fonts are all of the family "Chisel Test". They were
// made for these tests, and only have an "A", as a rectangle whose width tells
// the styles apart.
static std::filesystem::path font(const std::string& name) {
    return std::filesystem::path(CHISELCAD_TEST_FIXTURE_DIR) / "fonts" / name;
}

// Every result below was checked against OpenSCAD 2021.01, except where noted.
TEST_CASE("FontLibrary:finds a font by its name", "[font-library][issue149]") {
    FontLibrary fonts;
    REQUIRE(fonts.add(font("lib/bold.ttf")).empty());
    REQUIRE(fonts.add(font("light.ttf")).empty());
    REQUIRE(fonts.add(font("regular.ttf")).empty());

    auto find = [&](const std::string& name) {
        return fonts.find(name).path.filename().string();
    };
    CHECK(find("Chisel Test") == "regular.ttf");
    CHECK(find("chisel test") == "regular.ttf");
    CHECK(find("ChiselTest") == "regular.ttf");
    CHECK(find("Chisel Test:style=Regular") == "regular.ttf");
    CHECK(find("Chisel Test:style=Bold") == "bold.ttf");
    CHECK(find("CHISEL TEST:style=bold") == "bold.ttf");
    CHECK(find("Chisel Test-12:style=Bold") == "bold.ttf");
    CHECK(find("Chisel Test:weight=200:style=Bold") == "bold.ttf");
    CHECK(find("Nope,Chisel Test:style=Bold") == "bold.ttf");
    CHECK(find("Chisel Test,Nope:style=Bold") == "bold.ttf");
    CHECK(find("Chisel Test:Bold") == "bold.ttf");
    CHECK(find("Chisel Test:light") == "light.ttf");
    // Both of the names that a font with more than four styles has.
    CHECK(find("Chisel Test:style=Light") == "light.ttf");
    CHECK(find("Chisel Test Light") == "light.ttf");

    // An unknown style gives the regular one.
    CHECK(find("Chisel Test:style=Nope") == "regular.ttf");
    CHECK(fonts.find("Chisel Test:style=Nope").missingStyle == "Nope");
    CHECK(fonts.find("Chisel Test:style=Bold").missingStyle.empty());

    // OpenSCAD substitutes a system font for these.
    for (const char* name :
         {"", "Nope", "Chisel", "Chisel Test Bold", ":", ",", "-", "\\", ":style"}) {
        INFO(name);
        CHECK(find(name).empty());
    }
}

TEST_CASE("FontLibrary:reports files that aren't fonts", "[font-library][issue149]") {
    FontLibrary fonts;
    CHECK_FALSE(fonts.add(font("broken.ttf")).empty());
    CHECK_FALSE(fonts.add(font("missing.ttf")).empty());
    CHECK(fonts.find("Chisel Test").path.empty());

    // Cut off anywhere, a font isn't usable.
    std::ifstream in(font("regular.ttf"), std::ios::binary);
    const std::string whole((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto path = std::filesystem::temp_directory_path() / "chiselcad_truncated_font.ttf";
    for (std::size_t size = 0; size + 4 < whole.size(); ++size) {
        std::ofstream(path, std::ios::binary)
            .write(whole.data(), static_cast<std::streamsize>(size));
        INFO(size);
        CHECK_FALSE(fonts.add(path).empty());
    }
    std::filesystem::remove(path);
}
