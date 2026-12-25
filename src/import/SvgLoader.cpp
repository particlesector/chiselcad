#include "SvgLoader.h"

#include "MiniXml.h"
#include "util/PathUtf8.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <fstream>
#include <glm/glm.hpp>
#include <iterator>
#include <list>
#include <numbers>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

#ifdef _MSC_VER
#pragma warning(push)
#pragma warning(disable : 4702) // unreachable code, in Clipper's own functions
#endif
#include <clipper2/clipper.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

namespace chisel::io {

namespace {

namespace c2 = Clipper2Lib;

constexpr double kPi = std::numbers::pi;
constexpr int kPrecision = 6; // the decimals of a millimetre that Clipper keeps

// A <use> of something that uses something else can make any number of copies.
constexpr std::size_t kMaxElements = 1'000'000;
constexpr std::size_t kMaxPoints = 10'000'000;
constexpr int kMaxDepth = 256;
// In millimetres. Clipper calculates with 64 bit integers.
constexpr double kMaxCoordinate = 1e9;

// ---------------------------------------------------------------------------
// Reading values
// ---------------------------------------------------------------------------

// Reads the numbers and the commands of a path, and other lists of numbers.
class Scanner {
  public:
    explicit Scanner(std::string_view text) : m_text(text) {}

    bool atEnd() {
        skipSeparators();
        return m_pos >= m_text.size();
    }
    bool atLetter() { return !atEnd() && std::isalpha(static_cast<unsigned char>(m_text[m_pos])); }
    char next() { return m_text[m_pos++]; }

    // The next number, which may directly follow another one: "1.5.5-2" are three.
    std::optional<double> number() {
        skipSeparators();
        const std::size_t begin = m_pos;
        skipSign();
        std::size_t digits = skipDigits();
        if (m_pos < m_text.size() && m_text[m_pos] == '.') {
            ++m_pos;
            digits += skipDigits();
        }
        if (digits == 0) {
            m_pos = begin;
            return std::nullopt;
        }
        if (m_pos < m_text.size() && (m_text[m_pos] == 'e' || m_text[m_pos] == 'E')) {
            const std::size_t mantissaEnd = m_pos++;
            skipSign();
            if (skipDigits() == 0)
                m_pos = mantissaEnd; // the start of a unit like "em"
        }
        try {
            return std::stod(std::string(m_text.substr(begin, m_pos - begin)));
        } catch (...) { // too large or too small for a double
            return std::nullopt;
        }
    }

    // One of the flags of an arc. They need nothing in between: "a5 5 0 0110 0".
    std::optional<bool> flag() {
        if (atEnd() || (m_text[m_pos] != '0' && m_text[m_pos] != '1'))
            return std::nullopt;
        return next() == '1';
    }

    // Everything up to `end`, and moves behind it.
    std::string_view until(char end) {
        const std::size_t begin = m_pos;
        m_pos = std::min(m_text.find(end, begin), m_text.size());
        const auto text = m_text.substr(begin, m_pos - begin);
        m_pos = std::min(m_pos + 1, m_text.size());
        return text;
    }

  private:
    void skipSeparators() {
        while (m_pos < m_text.size() &&
               (std::isspace(static_cast<unsigned char>(m_text[m_pos])) || m_text[m_pos] == ','))
            ++m_pos;
    }
    void skipSign() {
        if (m_pos < m_text.size() && (m_text[m_pos] == '+' || m_text[m_pos] == '-'))
            ++m_pos;
    }
    std::size_t skipDigits() {
        const std::size_t begin = m_pos;
        while (m_pos < m_text.size() && std::isdigit(static_cast<unsigned char>(m_text[m_pos])))
            ++m_pos;
        return m_pos - begin;
    }

    std::string_view m_text;
    std::size_t m_pos = 0;
};

std::string_view trim(std::string_view s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
        s.remove_prefix(1);
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
        s.remove_suffix(1);
    return s;
}

std::vector<double> numbersIn(std::string_view text) {
    std::vector<double> numbers;
    Scanner scanner(text);
    while (const auto number = scanner.number())
        numbers.push_back(*number);
    return numbers;
}

struct Length {
    double value = 0.0;
    std::string unit;
};

std::optional<Length> parseLength(std::string_view text) {
    Scanner scanner(text);
    const auto value = scanner.number();
    if (!value)
        return std::nullopt;
    std::string unit;
    while (!scanner.atEnd())
        unit += static_cast<char>(std::tolower(static_cast<unsigned char>(scanner.next())));
    return Length{*value, unit};
}

// The size of an absolute unit, or nothing for others.
std::optional<double> millimetresPer(std::string_view unit) {
    static const std::unordered_map<std::string_view, double> kUnits{
        {"mm", 1.0},         {"cm", 10.0},       {"q", 0.25},        {"in", 25.4},
        {"pt", 25.4 / 72.0}, {"pc", 25.4 / 6.0}, {"px", 25.4 / 96.0}};
    const auto it = kUnits.find(unit);
    return it == kUnits.end() ? std::nullopt : std::optional(it->second);
}

// ---------------------------------------------------------------------------
// Transforms
// ---------------------------------------------------------------------------
glm::dvec2 apply(const glm::dmat3& m, glm::dvec2 p) {
    return glm::dvec2(m * glm::dvec3(p, 1.0));
}

// By the entries of matrix(a b c d e f)
glm::dmat3 affine(double a, double b, double c, double d, double e, double f) {
    return {{a, b, 0.0}, {c, d, 0.0}, {e, f, 1.0}};
}

glm::dmat3 translation(double x, double y) {
    return affine(1.0, 0.0, 0.0, 1.0, x, y);
}

// By how much it scales lengths on average
double scaleOf(const glm::dmat3& m) {
    return std::sqrt(std::fabs(m[0][0] * m[1][1] - m[0][1] * m[1][0]));
}

// The value of a transform attribute. What isn't understood is left out.
glm::dmat3 parseTransform(std::string_view text) {
    glm::dmat3 m(1.0);
    Scanner scanner(text);
    while (!scanner.atEnd()) {
        const std::string_view name = trim(scanner.until('('));
        const std::vector<double> v = numbersIn(scanner.until(')'));
        const auto at = [&](std::size_t i, double def) {
            return i < v.size() ? v[i] : def;
        };
        if (v.empty())
            continue;
        const double angle = v[0] * kPi / 180.0;
        if (name == "matrix" && v.size() >= 6) {
            m = m * affine(v[0], v[1], v[2], v[3], v[4], v[5]);
        } else if (name == "translate") {
            m = m * translation(v[0], at(1, 0.0));
        } else if (name == "scale") {
            m = m * affine(v[0], 0.0, 0.0, at(1, v[0]), 0.0, 0.0);
        } else if (name == "rotate") {
            const double c = std::cos(angle), s = std::sin(angle);
            m = m * translation(at(1, 0.0), at(2, 0.0)) * affine(c, s, -s, c, 0.0, 0.0) *
                translation(-at(1, 0.0), -at(2, 0.0));
        } else if (name == "skewX") {
            m = m * affine(1.0, 0.0, std::tan(angle), 1.0, 0.0, 0.0);
        } else if (name == "skewY") {
            m = m * affine(1.0, std::tan(angle), 0.0, 1.0, 0.0, 0.0);
        }
    }
    return m;
}

struct ViewBox {
    double x = 0.0, y = 0.0, width = 0.0, height = 0.0;
};

std::optional<ViewBox> parseViewBox(std::string_view text) {
    const auto v = numbersIn(text);
    if (v.size() != 4 || v[2] <= 0.0 || v[3] <= 0.0)
        return std::nullopt;
    return ViewBox{v[0], v[1], v[2], v[3]};
}

// Fits a viewBox into a page or viewport of the given size.
glm::dmat3 fit(const ViewBox& box, glm::dvec2 size, std::string_view aspectRatio) {
    double sx = size.x / box.width, sy = size.y / box.height;
    double alignX = 0.5, alignY = 0.5;
    if (aspectRatio.find("none") == std::string_view::npos) {
        const bool slice = aspectRatio.find("slice") != std::string_view::npos;
        sx = sy = slice ? std::max(sx, sy) : std::min(sx, sy);
        const auto has = [&](const char* s) {
            return aspectRatio.find(s) != std::string_view::npos;
        };
        alignX = has("xMin") ? 0.0 : has("xMax") ? 1.0 : 0.5;
        alignY = has("YMin") ? 0.0 : has("YMax") ? 1.0 : 0.5;
    }
    const double x = (size.x - box.width * sx) * alignX;
    const double y = (size.y - box.height * sy) * alignY;
    return affine(sx, 0.0, 0.0, sy, x - box.x * sx, y - box.y * sy);
}

// ---------------------------------------------------------------------------
// Paths
// ---------------------------------------------------------------------------
struct SubPath {
    std::vector<glm::dvec2> points;
    bool closed = false;
};

class PathBuilder {
  public:
    // `scale`: the size of a unit in millimetres
    PathBuilder(const CurveResolution& resolution, double scale, std::size_t maxPoints)
        : m_resolution(resolution), m_scale(scale), m_maxPoints(maxPoints) {}

    // Whether it has more points than allowed. No more are added then.
    bool isFull() const { return m_numPoints > m_maxPoints; }

    std::vector<SubPath> take() {
        finish(false);
        return std::move(m_subPaths);
    }

    void moveTo(glm::dvec2 p) {
        finish(false);
        m_current = m_start = p;
    }
    void lineTo(glm::dvec2 p) {
        // After a "Z", the next part starts where the last one did.
        if (m_points.empty())
            m_points.push_back(m_current);
        m_current = p;
        if (isFull())
            return;
        ++m_numPoints;
        m_points.push_back(p);
    }
    void cubicTo(glm::dvec2 b, glm::dvec2 c, glm::dvec2 d) {
        const glm::dvec2 a = m_current;
        const int segments = m_resolution.perCurve();
        for (int i = 1; i < segments; ++i) {
            const double t = static_cast<double>(i) / segments, u = 1.0 - t;
            lineTo(u * u * u * a + 3.0 * u * u * t * b + 3.0 * u * t * t * c + t * t * t * d);
        }
        lineTo(d);
    }
    void quadraticTo(glm::dvec2 b, glm::dvec2 c) {
        const glm::dvec2 a = m_current;
        const int segments = m_resolution.perCurve();
        for (int i = 1; i < segments; ++i) {
            const double t = static_cast<double>(i) / segments, u = 1.0 - t;
            lineTo(u * u * a + 2.0 * u * t * b + t * t * c);
        }
        lineTo(c);
    }

    // The conversion to a centre and angles is the one in the SVG specification's
    // implementation notes (B.2.4).
    void arcTo(glm::dvec2 r, double rotation, bool large, bool sweep, glm::dvec2 end) {
        const glm::dvec2 begin = m_current;
        r = glm::abs(r);
        if (r.x <= 0.0 || r.y <= 0.0 || begin == end) {
            lineTo(end);
            return;
        }
        const glm::dmat2 rotate{{std::cos(rotation), std::sin(rotation)},
                                {-std::sin(rotation), std::cos(rotation)}};
        const glm::dvec2 p = glm::transpose(rotate) * ((begin - end) * 0.5);
        const double lambda = glm::dot(p / r, p / r);
        if (lambda > 1.0) // too small to reach the end
            r *= std::sqrt(lambda);
        const double rx2 = r.x * r.x, ry2 = r.y * r.y;
        const double q = rx2 * p.y * p.y + ry2 * p.x * p.x;
        const double factor = std::sqrt(std::max(0.0, (rx2 * ry2 - q) / q));
        const glm::dvec2 c =
            (large == sweep ? -factor : factor) * glm::dvec2(r.x * p.y / r.y, -r.y * p.x / r.x);
        const glm::dvec2 centre = rotate * c + (begin + end) * 0.5;

        const glm::dvec2 from = (p - c) / r, to = (-p - c) / r;
        const double angle = std::atan2(from.y, from.x);
        double delta = std::atan2(to.y, to.x) - angle;
        if (sweep && delta < 0.0)
            delta += 2.0 * kPi;
        else if (!sweep && delta > 0.0)
            delta -= 2.0 * kPi;
        const int segments = m_resolution.perArc(std::max(r.x, r.y) * m_scale, delta);
        for (int i = 1; i < segments; ++i) {
            const double a = angle + delta * i / segments;
            lineTo(centre + rotate * (r * glm::dvec2(std::cos(a), std::sin(a))));
        }
        lineTo(end);
    }
    void close() {
        finish(true);
        m_current = m_start;
    }
    glm::dvec2 current() const { return m_current; }

  private:
    void finish(bool closed) {
        if (m_points.size() >= 2)
            m_subPaths.push_back({std::move(m_points), closed});
        m_points.clear();
    }

    CurveResolution m_resolution;
    double m_scale;
    std::size_t m_maxPoints;
    std::size_t m_numPoints = 0;
    std::vector<SubPath> m_subPaths;
    std::vector<glm::dvec2> m_points; // of the part that isn't finished
    glm::dvec2 m_current{0.0}, m_start{0.0};
};

// Reads the "d" attribute of a path. As the specification asks for, a path with an error
// is drawn up to there.
void parsePath(std::string_view d, PathBuilder& path) {
    Scanner scanner(d);
    char command = 0;
    char previous = 0;         // the command before that, in upper case
    glm::dvec2 control(0.0);   // the last control point, which S and T mirror
    std::array<double, 7> v{}; // the command's numbers
    const auto read = [&](std::size_t begin, std::size_t end) {
        for (std::size_t i = begin; i < end; ++i) {
            const auto number = scanner.number();
            if (!number)
                return false;
            v[i] = *number;
        }
        return true;
    };

    while (!scanner.atEnd() && !path.isFull()) {
        if (scanner.atLetter())
            command = scanner.next();
        const bool relative = std::islower(static_cast<unsigned char>(command)) != 0;
        const char type = static_cast<char>(std::toupper(static_cast<unsigned char>(command)));
        if (previous == 0 && type != 'M')
            return;
        const glm::dvec2 current = path.current();
        const glm::dvec2 origin = relative ? current : glm::dvec2(0.0);
        const auto point = [&](std::size_t i) {
            return origin + glm::dvec2(v[i], v[i + 1]);
        };

        switch (type) {
        case 'M':
            if (!read(0, 2))
                return;
            path.moveTo(point(0));
            command = relative ? 'l' : 'L'; // for the points that follow without a command
            break;
        case 'L':
            if (!read(0, 2))
                return;
            path.lineTo(point(0));
            break;
        case 'H':
            if (!read(0, 1))
                return;
            path.lineTo({origin.x + v[0], current.y});
            break;
        case 'V':
            if (!read(0, 1))
                return;
            path.lineTo({current.x, origin.y + v[0]});
            break;
        case 'C':
            if (!read(0, 6))
                return;
            control = point(2);
            path.cubicTo(point(0), control, point(4));
            break;
        case 'S': {
            if (!read(0, 4))
                return;
            const bool smooth = previous == 'C' || previous == 'S';
            const glm::dvec2 first = smooth ? 2.0 * current - control : current;
            control = point(0);
            path.cubicTo(first, control, point(2));
            break;
        }
        case 'Q':
            if (!read(0, 4))
                return;
            control = point(0);
            path.quadraticTo(control, point(2));
            break;
        case 'T':
            if (!read(0, 2))
                return;
            control = previous == 'Q' || previous == 'T' ? 2.0 * current - control : current;
            path.quadraticTo(control, point(0));
            break;
        case 'A': {
            if (!read(0, 3))
                return;
            const auto large = scanner.flag();
            const auto sweep = scanner.flag();
            if (!large || !sweep || !read(5, 7))
                return;
            path.arcTo({v[0], v[1]}, std::fmod(v[2], 360.0) * kPi / 180.0, *large, *sweep,
                       point(5));
            break;
        }
        case 'Z':
            path.close();
            command = 0; // takes no numbers, so one that follows can't repeat it
            break;
        default:
            return;
        }
        previous = type;
    }
}

// ---------------------------------------------------------------------------
// The document
// ---------------------------------------------------------------------------
struct Element {
    std::string tag;
    std::unordered_map<std::string, std::string> attributes;
    std::vector<std::size_t> children;
    std::string text;

    // Empty if it isn't there
    std::string_view operator[](const std::string& name) const {
        const auto it = attributes.find(name);
        return it == attributes.end() ? std::string_view{} : std::string_view(it->second);
    }
};

// The value of a property in a list like "fill:none; stroke:black". Empty if it isn't
// there.
std::string_view findDeclaration(std::string_view declarations, std::string_view name) {
    std::string_view found;
    Scanner scanner(declarations);
    while (!scanner.atEnd()) {
        const std::string_view declaration = scanner.until(';');
        const std::size_t colon = declaration.find(':');
        if (colon != std::string_view::npos && trim(declaration.substr(0, colon)) == name)
            found = trim(declaration.substr(colon + 1));
    }
    return trim(found.substr(0, found.find('!'))); // without "!important"
}

// What matters here of the style that elements inherit
struct Style {
    bool visible = true;
    bool fill = true;
    bool nonZero = false;
    double strokeWidth = 1.0;
    double miterLimit = 4.0;
    c2::EndType cap = c2::EndType::Butt;
    c2::JoinType join = c2::JoinType::Miter;
};

class Drawing {
  public:
    Drawing(const std::string& source, const SvgOptions& options) : m_options(options) {
        std::vector<std::size_t> open;
        for (auto& event : tokenizeXml(source)) {
            if (event.kind == XmlEvent::Kind::Start) {
                if (event.tag.starts_with("svg:"))
                    event.tag.erase(0, 4);
                const std::size_t index = m_elements.size();
                if (!open.empty())
                    m_elements[open.back()].children.push_back(index);
                if (const auto id = event.attrs.find("id"); id != event.attrs.end())
                    m_byId.emplace(id->second, index);
                m_elements.push_back({std::move(event.tag), std::move(event.attrs), {}, ""});
                open.push_back(index);
            } else if (event.kind == XmlEvent::Kind::End) {
                if (!open.empty())
                    open.pop_back();
            } else if (!open.empty() && m_elements[open.back()].tag == "style") {
                m_elements[open.back()].text += event.text;
            }
        }
        for (const auto& element : m_elements)
            if (element.tag == "style")
                addRules(element.text);
    }

    std::string error;
    std::set<std::string> unsupported;

    // The union of all shapes
    c2::PathsD draw() {
        const auto root = std::find_if(m_elements.begin(), m_elements.end(),
                                       [](const Element& e) { return e.tag == "svg"; });
        if (root == m_elements.end()) {
            error = "this isn't an SVG file";
            return {};
        }
        glm::dvec2 viewport;
        const glm::dmat3 page = pageTransform(*root, viewport);
        const auto style = styleOf(*root, {});
        if (style)
            drawChildren(*root, page, *style, viewport, 0);
        if (!error.empty())
            return {};
        return c2::Union(m_shapes, c2::FillRule::NonZero, kPrecision);
    }

  private:
    SvgOptions m_options;
    std::vector<Element> m_elements; // in the order of the file
    std::unordered_map<std::string, std::size_t> m_byId;
    // What the style sheets say about each selector. The texts are in m_styleSheets.
    static constexpr std::array<std::string_view, 11> kProperties{"display",
                                                                  "visibility",
                                                                  "fill",
                                                                  "fill-rule",
                                                                  "stroke-width",
                                                                  "stroke-linecap",
                                                                  "stroke-linejoin",
                                                                  "stroke-miterlimit",
                                                                  "clip-path",
                                                                  "mask",
                                                                  "transform"};
    using Rule = std::array<std::string_view, kProperties.size()>;
    std::unordered_map<std::string, Rule> m_rules;
    std::list<std::string> m_styleSheets;
    c2::PathsD m_shapes; // clean: outlines are counterclockwise, and holes clockwise
    std::size_t m_numDrawn = 0;
    std::size_t m_numPoints = 0;
    double m_unitsPerMillimetre = 1.0; // for lengths with a unit

    // The rules of a style sheet that apply to one class, id or type of elements. These
    // are the ones that drawing programs write.
    void addRules(const std::string& text) {
        std::string& css = m_styleSheets.emplace_back(text);
        for (std::size_t begin; (begin = css.find("/*")) != std::string::npos;) {
            const std::size_t end = css.find("*/", begin + 2);
            css.erase(begin, end == std::string::npos ? end : end + 2 - begin);
        }
        Scanner scanner(css);
        while (!scanner.atEnd()) {
            Scanner selectors(scanner.until('{'));
            const std::string_view declarations = scanner.until('}');
            Rule rule;
            for (std::size_t i = 0; i < kProperties.size(); ++i)
                rule[i] = findDeclaration(declarations, kProperties[i]);
            while (!selectors.atEnd()) {
                const auto selector = trim(selectors.until(','));
                if (selector.empty())
                    continue;
                Rule& all = m_rules[std::string(selector)];
                for (std::size_t i = 0; i < kProperties.size(); ++i)
                    if (!rule[i].empty())
                        all[i] = rule[i];
            }
        }
    }

    // One of kProperties. Empty if it isn't set for the element itself
    std::string_view property(const Element& e, const std::string& name) const {
        if (const auto own = findDeclaration(e["style"], name); !own.empty())
            return own;
        if (!m_rules.empty()) {
            const auto index = static_cast<std::size_t>(
                std::find(kProperties.begin(), kProperties.end(), name) - kProperties.begin());
            const auto inRule = [&](const std::string& selector) {
                const auto rule = m_rules.find(selector);
                return rule == m_rules.end() ? std::string_view{} : rule->second.at(index);
            };
            if (const auto value = inRule("#" + std::string(e["id"])); !value.empty())
                return value;
            std::string_view classes = trim(e["class"]);
            while (!classes.empty()) {
                const std::size_t end =
                    std::min(classes.find_first_of(" \t\r\n\f"), classes.size());
                const auto value = inRule("." + std::string(classes.substr(0, end)));
                if (!value.empty())
                    return value;
                classes = trim(classes.substr(end));
            }
            if (const auto value = inRule(e.tag); !value.empty())
                return value;
        }
        return trim(e[name]);
    }

    // Nothing if the element, and all in it, isn't displayed
    std::optional<Style> styleOf(const Element& e, Style style) const {
        if (property(e, "display") == "none")
            return std::nullopt;
        if (const auto v = property(e, "visibility"); !v.empty() && v != "inherit")
            style.visible = v == "visible";
        if (const auto v = property(e, "fill"); !v.empty() && v != "inherit")
            style.fill = v != "none" && v != "transparent";
        if (const auto v = property(e, "fill-rule"); !v.empty() && v != "inherit")
            style.nonZero = v == "nonzero";
        if (const auto v = length(property(e, "stroke-width")); v && *v > 0.0)
            style.strokeWidth = *v;
        if (const auto v = numbersIn(property(e, "stroke-miterlimit")); !v.empty())
            style.miterLimit = std::max(1.0, v[0]);
        if (const auto v = property(e, "stroke-linecap"); !v.empty() && v != "inherit")
            style.cap = v == "round"    ? c2::EndType::Round
                        : v == "square" ? c2::EndType::Square
                                        : c2::EndType::Butt;
        if (const auto v = property(e, "stroke-linejoin"); !v.empty() && v != "inherit")
            style.join = v == "round"   ? c2::JoinType::Round
                         : v == "bevel" ? c2::JoinType::Bevel
                                        : c2::JoinType::Miter;
        return style;
    }

    // A length in units of the drawing. `whole` is what 100% stands for.
    std::optional<double> length(std::string_view text, double whole = 0.0) const {
        const auto parsed = parseLength(text);
        if (!parsed)
            return std::nullopt;
        if (parsed->unit == "%")
            return parsed->value / 100.0 * whole;
        if (parsed->unit != "px")
            if (const auto millimetres = millimetresPer(parsed->unit))
                return parsed->value * *millimetres * m_unitsPerMillimetre;
        return parsed->value;
    }

    // From the units of the drawing to millimetres with y pointing up. Like in OpenSCAD
    // 2021.01, a size without a unit depends on `dpi`, and one in percent is that of the
    // viewBox in millimetres.
    glm::dmat3 pageTransform(const Element& root, glm::dvec2& viewport) {
        const auto box = parseViewBox(root["viewBox"]);
        bool inPercent = false;
        const auto size = [&](const char* name) -> std::optional<double> {
            const auto parsed = parseLength(root[name]);
            if (!parsed || parsed->value <= 0.0)
                return std::nullopt;
            if (parsed->unit == "%") {
                inPercent = true;
                return std::nullopt;
            }
            return parsed->value * millimetresPer(parsed->unit).value_or(25.4 / m_options.dpi);
        };
        const auto width = size("width");
        const auto height = size("height");

        glm::dvec2 page(width.value_or(0.0), height.value_or(0.0));
        glm::dmat3 toPage(1.0);
        if (box) {
            m_unitsPerMillimetre = 96.0 / 25.4;
            // What isn't given follows from the shape of the viewBox.
            const double scale = width       ? *width / box->width
                                 : height    ? *height / box->height
                                 : inPercent ? 1.0
                                             : 25.4 / m_options.dpi;
            page.x = width.value_or(box->width * scale);
            page.y = height.value_or(box->height * scale);
            toPage = fit(*box, page, root["preserveAspectRatio"]);
            viewport = {box->width, box->height};
        } else {
            viewport = page;
        }
        return affine(1.0, 0.0, 0.0, -1.0, 0.0, page.y) * toPage;
    }

    void drawChildren(const Element& e, const glm::dmat3& m, const Style& style,
                      glm::dvec2 viewport, int depth) {
        if (depth > kMaxDepth) {
            error = "SVG file has elements that use themselves, or are nested too deeply";
            return;
        }
        for (const std::size_t child : e.children)
            drawElement(m_elements[child], m, style, viewport, depth + 1);
    }

    // A <svg> or <symbol> in the drawing, which has a coordinate system of its own.
    // `sizes`: the element whose width and height count
    void drawViewport(const Element& e, const Element& sizes, glm::dmat3 m, const Style& style,
                      glm::dvec2 viewport, int depth) {
        const auto size = [&](const char* name, double whole) {
            const auto own = length(e[name], whole);
            return length(sizes[name], whole).value_or(own.value_or(whole));
        };
        viewport = {size("width", viewport.x), size("height", viewport.y)};
        if (viewport.x <= 0.0 || viewport.y <= 0.0)
            return;
        if (const auto box = parseViewBox(e["viewBox"])) {
            m = m * fit(*box, viewport, e["preserveAspectRatio"]);
            viewport = {box->width, box->height};
        }
        drawChildren(e, m, style, viewport, depth);
    }

    void drawElement(const Element& e, glm::dmat3 m, const Style& outerStyle, glm::dvec2 viewport,
                     int depth) {
        if (++m_numDrawn > kMaxElements)
            error = "SVG file has too many elements";
        if (!error.empty())
            return;
        static const std::set<std::string> kDrawn{
            "svg",     "g",       "a",    "switch",   "use",  "rect",  "circle",
            "ellipse", "polygon", "line", "polyline", "path", "image", "text"};
        if (!kDrawn.contains(e.tag))
            return; // e.g. <defs>, <title> or those of the drawing program
        const auto style = styleOf(e, outerStyle);
        if (!style)
            return;
        if (e.tag == "image" || e.tag == "text") {
            if (style->visible)
                unsupported.insert(e.tag);
            return;
        }
        for (const char* effect : {"clip-path", "mask"})
            if (const auto v = property(e, effect); !v.empty() && v != "none")
                unsupported.insert(effect);

        m = m * parseTransform(property(e, "transform"));
        const auto x = [&](const char* name) {
            return length(e[name], viewport.x).value_or(0.0);
        };
        const auto y = [&](const char* name) {
            return length(e[name], viewport.y).value_or(0.0);
        };

        if (e.tag == "g" || e.tag == "a" || e.tag == "switch") {
            drawChildren(e, m, *style, viewport, depth);
        } else if (e.tag == "svg") {
            drawViewport(e, e, m * translation(x("x"), y("y")), *style, viewport, depth);
        } else if (e.tag == "use") {
            std::string_view target = trim(e["href"]);
            if (target.empty())
                target = trim(e["xlink:href"]);
            const auto found =
                target.starts_with('#') ? m_byId.find(std::string(target.substr(1))) : m_byId.end();
            if (found == m_byId.end())
                return;
            const Element& used = m_elements[found->second];
            m = m * translation(x("x"), y("y"));
            if (depth > kMaxDepth) {
                error = "SVG file has elements that use themselves, or are nested too deeply";
            } else if (used.tag == "symbol" || used.tag == "svg") {
                if (const auto usedStyle = styleOf(used, *style))
                    drawViewport(used, e, m, *usedStyle, viewport, depth + 1);
            } else {
                drawElement(used, m, *style, viewport, depth + 1);
            }
        } else if (style->visible) {
            PathBuilder path(m_options.resolution, scaleOf(m), kMaxPoints - m_numPoints);
            // 100% of a length that is neither horizontal nor vertical
            const double diagonal = glm::length(viewport) / std::numbers::sqrt2;
            const double radius = length(e["r"], diagonal).value_or(0.0);
            if (e.tag == "rect")
                addRect(e, path, {x("x"), y("y")}, {x("width"), y("height")}, viewport);
            else if (e.tag == "circle")
                addEllipse(path, {x("cx"), y("cy")}, glm::dvec2(radius));
            else if (e.tag == "ellipse")
                addEllipse(path, {x("cx"), y("cy")}, {x("rx"), y("ry")});
            else if (e.tag == "line")
                addPoints(path, {x("x1"), y("y1"), x("x2"), y("y2")}, false);
            else if (e.tag == "path")
                parsePath(e["d"], path);
            else
                addPoints(path, numbersIn(e["points"]), e.tag == "polygon");
            if (path.isFull()) {
                error = "SVG file has too many points";
                return;
            }
            addShape(path.take(), m, *style, e.tag == "line");
        }
    }

    static void addPoints(PathBuilder& path, const std::vector<double>& v, bool isClosed) {
        for (std::size_t i = 0; i + 1 < v.size(); i += 2) {
            if (i == 0)
                path.moveTo({v[0], v[1]});
            else
                path.lineTo({v[i], v[i + 1]});
        }
        if (isClosed)
            path.close();
    }

    static void addEllipse(PathBuilder& path, glm::dvec2 c, glm::dvec2 r) {
        if (r.x <= 0.0 || r.y <= 0.0)
            return;
        path.moveTo({c.x + r.x, c.y});
        path.arcTo(r, 0.0, false, true, {c.x - r.x, c.y});
        path.arcTo(r, 0.0, false, true, {c.x + r.x, c.y});
        path.close();
    }

    void addRect(const Element& e, PathBuilder& path, glm::dvec2 p, glm::dvec2 size,
                 glm::dvec2 viewport) const {
        if (size.x <= 0.0 || size.y <= 0.0)
            return;
        // One that isn't given is the same as the other one.
        const auto rx = length(e["rx"], viewport.x), ry = length(e["ry"], viewport.y);
        glm::dvec2 r(rx.value_or(ry.value_or(0.0)), ry.value_or(rx.value_or(0.0)));
        r = glm::clamp(r, glm::dvec2(0.0), size * 0.5);
        const glm::dvec2 q = p + size;
        if (r.x <= 0.0 || r.y <= 0.0) {
            addPoints(path, {p.x, p.y, q.x, p.y, q.x, q.y, p.x, q.y}, true);
            return;
        }
        path.moveTo({p.x + r.x, p.y});
        path.lineTo({q.x - r.x, p.y});
        path.arcTo(r, 0.0, false, true, {q.x, p.y + r.y});
        path.lineTo({q.x, q.y - r.y});
        path.arcTo(r, 0.0, false, true, {q.x - r.x, q.y});
        path.lineTo({p.x + r.x, q.y});
        path.arcTo(r, 0.0, false, true, {p.x, q.y - r.y});
        path.lineTo({p.x, p.y + r.y});
        path.arcTo(r, 0.0, false, true, {p.x + r.x, p.y});
        path.close();
    }

    void addShape(const std::vector<SubPath>& subPaths, const glm::dmat3& m, const Style& style,
                  bool isLine) {
        c2::PathsD filled;
        for (const auto& subPath : subPaths) {
            m_numPoints += subPath.points.size();
            if (m_numPoints > kMaxPoints) {
                error = "SVG file has too many points";
                return;
            }
            c2::PathD outline;
            outline.reserve(subPath.points.size());
            for (const auto& point : subPath.points) {
                const glm::dvec2 p = apply(m, point);
                if (!(std::fabs(p.x) < kMaxCoordinate && std::fabs(p.y) < kMaxCoordinate)) {
                    error = "SVG file has coordinates that are too large";
                    return;
                }
                outline.emplace_back(p.x, p.y);
            }
            const bool isStroke = !subPath.closed &&
                                  (isLine || !style.fill ||
                                   c2::Union({outline}, c2::FillRule::EvenOdd, kPrecision).empty());
            if (isStroke)
                addStroke(subPath, m, style);
            else
                filled.push_back(std::move(outline));
        }
        append(c2::Union(filled, style.nonZero ? c2::FillRule::NonZero : c2::FillRule::EvenOdd,
                         kPrecision));
    }

    void addStroke(const SubPath& subPath, const glm::dmat3& m, const Style& style) {
        // In a size close to the final one, for the precision, but before the transform
        // that may stretch the stroke in one direction.
        const double scale = scaleOf(m);
        const double r = style.strokeWidth * 0.5 * scale;
        if (!(scale > 0.0 && r < kMaxCoordinate))
            return;
        c2::PathD line;
        for (const auto& point : subPath.points) {
            const glm::dvec2 p = point * scale;
            if (!(std::fabs(p.x) < kMaxCoordinate && std::fabs(p.y) < kMaxCoordinate)) {
                error = "SVG file has coordinates that are too large";
                return;
            }
            line.emplace_back(p.x, p.y);
        }
        const double arcTolerance = r * (1.0 - std::cos(kPi / m_options.resolution.perTurn(r)));
        c2::PathsD outlines = c2::InflatePaths({line}, r, style.join, style.cap, style.miterLimit,
                                               kPrecision, arcTolerance);
        for (auto& outline : outlines)
            for (auto& point : outline) {
                const glm::dvec2 p = apply(m, glm::dvec2(point.x, point.y) / scale);
                point = c2::PointD(p.x, p.y);
            }
        append(c2::Union(outlines, c2::FillRule::NonZero, kPrecision));
    }

    void append(c2::PathsD paths) {
        m_shapes.insert(m_shapes.end(), std::make_move_iterator(paths.begin()),
                        std::make_move_iterator(paths.end()));
    }
};

} // namespace

RawPolygon2D loadSvgPaths(const std::filesystem::path& path, const SvgOptions& options) {
    RawPolygon2D out;

    std::ifstream f(path, std::ios::binary);
    if (!f) {
        out.error = "Cannot open file: " + chisel::util::pathToUtf8(path);
        return out;
    }
    std::string src((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());

    Drawing drawing(src, options);
    const c2::PathsD outlines = drawing.draw();
    if (!drawing.unsupported.empty()) {
        std::string list;
        for (const auto& name : drawing.unsupported)
            list += (list.empty() ? "" : ", ") + name;
        out.warnings.push_back("these features of the SVG file aren't supported and are ignored: " +
                               list);
    }
    if (!drawing.error.empty()) {
        out.error = drawing.error;
        return out;
    }
    if (outlines.empty()) {
        out.error = "SVG file contains no shapes";
        return out;
    }

    const c2::PointD middle =
        options.center ? c2::GetBounds(outlines).MidPoint() : c2::PointD(0.0, 0.0);
    for (const auto& outline : outlines) {
        std::vector<int> indices;
        indices.reserve(outline.size());
        for (const auto& p : outline) {
            indices.push_back(static_cast<int>(out.points.size()));
            out.points.emplace_back(static_cast<float>(p.x - middle.x),
                                    static_cast<float>(p.y - middle.y));
        }
        out.paths.push_back(std::move(indices));
    }
    return out;
}

} // namespace chisel::io
