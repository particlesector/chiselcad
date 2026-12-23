#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace chisel::io {

// ---------------------------------------------------------------------------
// FontLibrary — the fonts that text() can select by name: those that the script
// `use`s, and the bundled one. The system's own fonts aren't searched.
// ---------------------------------------------------------------------------
class FontLibrary {
  public:
    // Returns an error message, or an empty string if the font was added.
    std::string add(const std::filesystem::path& path);

    struct Match {
        std::filesystem::path path; // empty if no font has the family
        // Set if the family doesn't have the requested style, and `path` is the
        // regular one instead.
        std::string missingStyle;
    };
    // Finds a font by a name like OpenSCAD's: "Family", "Family:style=Bold",
    // "Family:Bold", or "First Choice,Second Choice:style=Bold". Upper and lower case and spaces
    // don't matter. Of equally good fonts, the one added first is taken.
    Match find(const std::string& name) const;

  private:
    // One for each name of each font.
    struct Entry {
        std::filesystem::path path;
        std::string family; // normalized, like the style
        std::string style;
    };
    std::vector<Entry> m_fonts;
};

} // namespace chisel::io
