#include "FontLibrary.h"

#include "StbFontBackend.h"

#include <algorithm>
#include <string_view>

namespace chisel::io {

namespace {

std::string normalize(std::string_view name) {
    std::string out;
    for (const char c : name)
        if (c != ' ')
            out += c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    return out;
}

// The parts of a fontconfig pattern, families[-size][:property=value...], that
// matter here. A backslash makes the next character an ordinary one.
struct Pattern {
    std::vector<std::string> families; // normalized
    std::string style;                 // as written
};

Pattern parsePattern(std::string_view text) {
    Pattern pattern;
    std::size_t i = 0;
    // Reads up to one of `stops`, or to the end.
    auto read = [&](std::string_view stops) {
        std::string out;
        for (; i < text.size() && stops.find(text[i]) == std::string_view::npos; ++i) {
            if (text[i] == '\\' && i + 1 < text.size())
                ++i;
            out += text[i];
        }
        return out;
    };
    // Whether a '-' here introduces a size, rather than being part of a name.
    auto atSize = [&] {
        const auto end = std::min(text.find_first_of(",:", i), text.size());
        const auto size = text.substr(i + 1, end - i - 1);
        return !size.empty() && size.find_first_not_of("0123456789.") == std::string_view::npos;
    };

    std::string family;
    while (i < text.size() && text[i] != ':') {
        family += read(",:-");
        if (i < text.size() && text[i] == '-') {
            if (atSize())
                read(",:");
            else
                family += text[i++];
        } else if (i < text.size() && text[i] == ',') {
            pattern.families.push_back(normalize(family));
            family.clear();
            ++i;
        }
    }
    pattern.families.push_back(normalize(family));

    // Without "style=", as in "Roboto:Bold" or "Roboto:Bold:Italic".
    std::string shortStyle;
    while (i < text.size()) {
        ++i; // ':'
        const std::string key = read("=:");
        if (i < text.size() && text[i] == '=') {
            ++i;
            const std::string value = read(":");
            if (key == "style")
                pattern.style = value;
        } else {
            shortStyle += key;
        }
    }
    if (pattern.style.empty())
        pattern.style = shortStyle;
    return pattern;
}

} // namespace

std::string FontLibrary::add(const std::filesystem::path& path) {
    std::string error;
    const LoadedFont font = loadFont(path, error);
    if (!font.valid)
        return error;
    for (const auto& name : fontNames(font))
        m_fonts.push_back({path, normalize(name.family), normalize(name.style)});
    return {};
}

FontLibrary::Match FontLibrary::find(const std::string& name) const {
    const Pattern pattern = parsePattern(name);
    const std::string style = normalize(pattern.style);

    for (const auto& family : pattern.families) {
        const Entry* first = nullptr;
        const Entry* regular = nullptr;
        for (const auto& font : m_fonts) {
            if (font.family != family)
                continue;
            if (!style.empty() && font.style == style)
                return {font.path, {}};
            if (!first)
                first = &font;
            if (!regular && font.style == "regular")
                regular = &font;
        }
        if (first)
            return {(regular ? regular : first)->path, pattern.style};
    }
    return {};
}

} // namespace chisel::io
