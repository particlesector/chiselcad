#include "DxfLoader.h"

#include "util/PathUtf8.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <map>
#include <numbers>
#include <optional>
#include <set>
#include <unordered_map>
#include <utility>

namespace chisel::io {

namespace {

constexpr double kPi = std::numbers::pi;

// A few lines of DXF can describe any number of copies: blocks in blocks, and arrays.
constexpr std::size_t kMaxPoints = 10'000'000;
constexpr int kMaxBlockDepth = 64;

using Points = std::vector<glm::dvec2>;

std::string trim(const std::string& s) {
    std::size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos)
        return "";
    std::size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

std::optional<double> toNumber(std::string text) {
    // Some programs write the decimal comma of the system's language.
    std::replace(text.begin(), text.end(), ',', '.');
    try {
        const double value = std::stod(text);
        return std::isfinite(value) ? std::optional(value) : std::nullopt;
    } catch (...) {
        return std::nullopt;
    }
}

// One DXF entity: its type ("LINE", "CIRCLE", "LWPOLYLINE", ...) plus every
// (group code, value) pair recorded between its own "0" line and the next.
struct Entity {
    std::string type;
    std::vector<std::pair<int, std::string>> fields;

    double getDouble(int code, double def = 0.0) const {
        for (const auto& [c, v] : fields)
            if (c == code)
                return toNumber(v).value_or(def);
        return def;
    }
    int getInt(int code, int def = 0) const {
        for (const auto& [c, v] : fields)
            if (c == code) {
                try {
                    return std::stoi(v);
                } catch (...) {
                    return def;
                }
            }
        return def;
    }
    std::string getString(int code) const {
        for (const auto& [c, v] : fields)
            if (c == code)
                return v;
        return "";
    }
    glm::dvec2 getPoint(int codeX) const { return {getDouble(codeX), getDouble(codeX + 10)}; }
};

struct Block {
    glm::dvec2 base{0.0};
    std::vector<Entity> entities;
};

struct Transform {
    glm::dmat2 linear{1.0};
    glm::dvec2 offset{0.0};

    glm::dvec2 operator()(glm::dvec2 p) const { return linear * p + offset; }
    Transform operator*(const Transform& inner) const {
        return {linear * inner.linear, (*this)(inner.offset)};
    }
    // The length of the longest image of a vector of length 1, at most a bit too large.
    double scale() const {
        return std::sqrt(glm::dot(linear[0], linear[0]) + glm::dot(linear[1], linear[1]));
    }
};

// ---------------------------------------------------------------------------
// Collector: turns entities into closed outlines, and pieces to be joined later
// ---------------------------------------------------------------------------
class Collector {
  public:
    Collector(const std::map<std::string, Block>& blocks, std::string layer,
              const CurveResolution& resolution)
        : m_blocks(blocks), m_layer(std::move(layer)), m_resolution(resolution) {}

    std::vector<Points> closed;
    std::vector<Points> pieces;
    std::map<std::string, int> unsupported; // how many of which type
    std::string error;

    void add(const std::vector<Entity>& entities, const Transform& outer = {},
             const std::string& insertLayer = "0", int depth = 0) {
        for (std::size_t i = 0; i < entities.size() && error.empty(); ++i) {
            const Entity& e = entities[i];
            std::string layer = e.getString(8);
            if (layer.empty() || layer == "0")
                layer = insertLayer;

            if (e.type == "INSERT") {
                addInsert(e, outer * plane(e), layer, depth);
                continue;
            }
            if (!m_layer.empty() && layer != m_layer)
                continue;

            if (e.type == "LINE") {
                addPiece({outer(e.getPoint(10)), outer(e.getPoint(11))});
            } else if (e.type == "CIRCLE") {
                addArc(outer * plane(e), e.getPoint(10), e.getDouble(40), 0.0, 2.0 * kPi);
            } else if (e.type == "ARC") {
                const double begin = e.getDouble(50) * kPi / 180.0;
                addArc(outer * plane(e), e.getPoint(10), e.getDouble(40), begin,
                       sweep(begin, e.getDouble(51) * kPi / 180.0));
            } else if (e.type == "ELLIPSE") {
                addEllipse(outer, e);
            } else if (e.type == "LWPOLYLINE") {
                addPolyline(outer * plane(e), lightVertices(e), (e.getInt(70) & 1) != 0);
            } else if (e.type == "POLYLINE") {
                std::vector<glm::dvec3> vertices;
                for (; i + 1 < entities.size() && entities[i + 1].type == "VERTEX"; ++i) {
                    const Entity& v = entities[i + 1];
                    if ((v.getInt(70) & 16) == 0) // not a control point of a spline
                        vertices.emplace_back(v.getPoint(10), v.getDouble(42));
                }
                const int flags = e.getInt(70);
                if ((flags & (16 | 64)) != 0)
                    ++unsupported["polygon mesh"];
                else
                    addPolyline(outer * plane(e), vertices, (flags & 1) != 0);
            } else if (!isAnnotation(e.type)) {
                ++unsupported[e.type];
            }
        }
    }

  private:
    const std::map<std::string, Block>& m_blocks;
    std::string m_layer;
    CurveResolution m_resolution;
    std::size_t m_numPoints = 0;
    std::size_t m_numInserts = 0;

    // Entities that aren't part of an outline
    static bool isAnnotation(const std::string& type) {
        static const std::set<std::string> kTypes{
            "ATTDEF", "ATTRIB", "DIMENSION", "HATCH",     "IMAGE",  "LEADER",   "MTEXT",   "POINT",
            "RAY",    "SEQEND", "TEXT",      "TOLERANCE", "VERTEX", "VIEWPORT", "WIPEOUT", "XLINE"};
        return kTypes.contains(type);
    }

    // Flat entities have coordinates in a plane of their own. In a drawing it can only
    // be seen from behind, after mirroring: then x points to the left.
    static Transform plane(const Entity& e) {
        Transform t;
        if (e.getDouble(230, 1.0) < 0.0)
            t.linear[0][0] = -1.0;
        return t;
    }

    // From one angle to another one, counterclockwise. The whole way round if they're
    // the same.
    static double sweep(double begin, double end) {
        const double angle = std::fmod(end - begin, 2.0 * kPi);
        return angle > 1e-9 ? angle : angle + 2.0 * kPi;
    }

    bool countPoints(std::size_t count) {
        m_numPoints += count;
        if (m_numPoints > kMaxPoints)
            error = "DXF file has too many points";
        return error.empty();
    }

    void addPiece(Points points) {
        if (countPoints(points.size()))
            pieces.push_back(std::move(points));
    }

    // `at` gives the point at an angle.
    template <typename At>
    void addCurve(At at, double begin, double angle, int segments) {
        const bool full = angle >= 2.0 * kPi - 1e-9;
        if (full)
            segments = std::max(3, segments);
        const int count = full ? segments : segments + 1;
        if (!countPoints(static_cast<std::size_t>(count)))
            return;
        Points points;
        points.reserve(static_cast<std::size_t>(count));
        for (int s = 0; s < count; ++s)
            points.push_back(at(begin + angle * s / segments));
        (full ? closed : pieces).push_back(std::move(points));
    }

    void addArc(const Transform& t, glm::dvec2 centre, double r, double begin, double angle) {
        if (r <= 0.0)
            return;
        addCurve([&](double a) { return t(centre + r * glm::dvec2(std::cos(a), std::sin(a))); },
                 begin, angle, m_resolution.perArc(r * t.scale(), angle));
    }

    void addEllipse(const Transform& t, const Entity& e) {
        const glm::dvec2 centre = e.getPoint(10);
        const glm::dvec2 major = e.getPoint(11);
        glm::dvec2 minor = glm::dvec2(-major.y, major.x) * e.getDouble(40, 1.0);
        if (e.getDouble(230, 1.0) < 0.0)
            minor = -minor;
        const double r = glm::length(major);
        if (r <= 0.0)
            return;
        const double begin = e.getDouble(41, 0.0);
        const double angle = sweep(begin, e.getDouble(42, 2.0 * kPi));
        addCurve([&](double a) { return t(centre + std::cos(a) * major + std::sin(a) * minor); },
                 begin, angle, m_resolution.perArc(r * t.scale(), angle));
    }

    // The vertices of a LWPOLYLINE: x and y, and the bulge of the segment that starts
    // there. A 10 (x) starts a vertex, the other values follow in any order.
    static std::vector<glm::dvec3> lightVertices(const Entity& e) {
        std::vector<glm::dvec3> vertices;
        for (const auto& [code, value] : e.fields) {
            if (code == 10)
                vertices.emplace_back(toNumber(value).value_or(0.0), 0.0, 0.0);
            else if (code == 20 && !vertices.empty())
                vertices.back().y = toNumber(value).value_or(0.0);
            else if (code == 42 && !vertices.empty())
                vertices.back().z = toNumber(value).value_or(0.0);
        }
        return vertices;
    }

    void addPolyline(const Transform& t, const std::vector<glm::dvec3>& vertices, bool isClosed) {
        if (vertices.size() < 2)
            return;
        Points points;
        const std::size_t numSegments = vertices.size() - (isClosed ? 0 : 1);
        for (std::size_t i = 0; i < numSegments; ++i) {
            const glm::dvec2 a(vertices[i]);
            const glm::dvec2 b(vertices[(i + 1) % vertices.size()]);
            points.push_back(t(a));
            addBulge(points, t, a, b, vertices[i].z);
            if (points.size() > kMaxPoints)
                break;
        }
        if (!isClosed) {
            points.push_back(t(glm::dvec2(vertices.back())));
            addPiece(std::move(points));
        } else if (countPoints(points.size()) && points.size() >= 3) {
            closed.push_back(std::move(points));
        }
    }

    // The points between a and b on the arc that a bulge describes: the tangent of a
    // quarter of its angle, positive if it's counterclockwise.
    void addBulge(Points& points, const Transform& t, glm::dvec2 a, glm::dvec2 b,
                  double bulge) const {
        const double chord = glm::length(b - a);
        if (std::fabs(bulge) < 1e-9 || chord <= 0.0)
            return;
        const double angle = 4.0 * std::atan(bulge);
        // From the middle of the chord to the centre, to the left of a -> b
        const double height = chord * (1.0 - bulge * bulge) / (4.0 * bulge);
        const glm::dvec2 left = glm::dvec2(a.y - b.y, b.x - a.x) / chord;
        const glm::dvec2 centre = (a + b) * 0.5 + left * height;
        const glm::dvec2 r = a - centre;
        const int segments = m_resolution.perArc(glm::length(r) * t.scale(), angle);
        for (int s = 1; s < segments; ++s) {
            const double phi = angle * s / segments;
            const double c = std::cos(phi), d = std::sin(phi);
            points.push_back(t(centre + glm::dvec2(c * r.x - d * r.y, d * r.x + c * r.y)));
        }
    }

    void addInsert(const Entity& e, const Transform& outer, const std::string& layer, int depth) {
        const auto block = m_blocks.find(e.getString(2));
        if (block == m_blocks.end())
            return;
        if (depth >= kMaxBlockDepth) {
            error = "DXF file has blocks that contain themselves, or are nested too deeply";
            return;
        }
        const double angle = e.getDouble(50) * kPi / 180.0;
        const glm::dmat2 rotation{{std::cos(angle), std::sin(angle)},
                                  {-std::sin(angle), std::cos(angle)}};
        const glm::dmat2 scale{{e.getDouble(41, 1.0), 0.0}, {0.0, e.getDouble(42, 1.0)}};
        const int columns = std::max(1, e.getInt(70, 1));
        const int rows = std::max(1, e.getInt(71, 1));
        for (int row = 0; row < rows; ++row) {
            for (int column = 0; column < columns; ++column) {
                // Counted as well, because a block can be empty
                if (++m_numInserts > kMaxPoints)
                    error = "DXF file has too many blocks";
                if (!error.empty())
                    return;
                const glm::dvec2 cell(column * e.getDouble(44), row * e.getDouble(45));
                Transform inner{rotation * scale, e.getPoint(10) + rotation * cell};
                inner.offset -= inner.linear * block->second.base;
                add(block->second.entities, outer * inner, layer, depth + 1);
            }
        }
    }
};

// ---------------------------------------------------------------------------
// Joining pieces into outlines
// ---------------------------------------------------------------------------

// Numbers points so that those closer together than `tolerance` have the same number.
class PointIndex {
  public:
    explicit PointIndex(double tolerance) : m_tolerance(tolerance) {}

    std::size_t operator()(glm::dvec2 p) {
        const auto x = static_cast<std::int64_t>(std::floor(p.x / m_tolerance));
        const auto y = static_cast<std::int64_t>(std::floor(p.y / m_tolerance));
        for (std::int64_t i = x - 1; i <= x + 1; ++i)
            for (std::int64_t j = y - 1; j <= y + 1; ++j)
                if (const auto cell = m_cells.find({i, j}); cell != m_cells.end())
                    for (const std::size_t index : cell->second)
                        if (glm::length(m_points[index] - p) <= m_tolerance)
                            return index;
        m_cells[{x, y}].push_back(m_points.size());
        m_points.push_back(p);
        return m_points.size() - 1;
    }

    std::size_t size() const { return m_points.size(); }

  private:
    double m_tolerance;
    Points m_points;
    std::map<std::pair<std::int64_t, std::int64_t>, std::vector<std::size_t>> m_cells;
};

// Pieces that are there twice would cancel each other out: with the even-odd rule, the
// second one ends what the first one starts.
void removeDuplicates(std::vector<Points>& all, double tolerance) {
    std::set<std::vector<std::pair<std::int64_t, std::int64_t>>> seen;
    std::erase_if(all, [&](const Points& points) {
        std::vector<std::pair<std::int64_t, std::int64_t>> key;
        key.reserve(points.size());
        for (const auto& p : points)
            key.emplace_back(std::llround(p.x / tolerance), std::llround(p.y / tolerance));
        if (key.back() < key.front())
            std::reverse(key.begin(), key.end());
        return !seen.insert(std::move(key)).second;
    });
}

// One of the two ends of a piece: 2 * i is the start of piece i, 2 * i + 1 its end.
struct PieceEnd {
    std::size_t id;
    glm::dvec2 direction; // from there into the piece
    glm::dvec2 other;     // the piece's other end
};

// Chooses which pieces continue each other at a point where several meet: those that go
// on in the straightest line. If their number is odd, one of them ends there.
void pairEnds(std::vector<PieceEnd> ends, std::vector<std::size_t>& partner) {
    // The result mustn't depend on the order of the pieces in the file.
    std::sort(ends.begin(), ends.end(), [](const PieceEnd& a, const PieceEnd& b) {
        const auto key = [](const PieceEnd& e) {
            return std::array{std::atan2(e.direction.y, e.direction.x), e.other.x, e.other.y};
        };
        return key(a) < key(b);
    });
    const auto pair = [&](const PieceEnd& a, const PieceEnd& b) {
        partner[a.id] = b.id;
        partner[b.id] = a.id;
    };
    // Where very many meet, each just goes with the one half way round.
    if (ends.size() > 32) {
        const std::size_t half = ends.size() / 2;
        for (std::size_t i = 0; i < half; ++i)
            pair(ends[i], ends[i + half]);
        return;
    }
    struct Candidate {
        double bend; // -1 is straight on, 1 is back
        std::size_t a, b;
    };
    std::vector<Candidate> candidates;
    for (std::size_t a = 0; a < ends.size(); ++a)
        for (std::size_t b = a + 1; b < ends.size(); ++b)
            candidates.push_back({glm::dot(ends[a].direction, ends[b].direction), a, b});
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const Candidate& a, const Candidate& b) { return a.bend < b.bend; });
    std::vector<bool> taken(ends.size(), false);
    for (const auto& c : candidates)
        if (!taken[c.a] && !taken[c.b]) {
            taken[c.a] = taken[c.b] = true;
            pair(ends[c.a], ends[c.b]);
        }
}

// Follows the pieces from end to end until there's no way on: first the chains, which
// have two ends, and then what is left, which are closed loops.
std::vector<Points> joinPieces(const std::vector<Points>& pieces, double tolerance) {
    PointIndex indexOf(tolerance);
    std::vector<std::vector<PieceEnd>> at; // the ends at each point
    const auto addEnd = [&](std::size_t id, glm::dvec2 end, glm::dvec2 next, glm::dvec2 other) {
        const std::size_t point = indexOf(end);
        at.resize(std::max(at.size(), point + 1));
        const double length = glm::length(next - end);
        at[point].push_back({id, length > 0.0 ? (next - end) / length : glm::dvec2(0.0), other});
    };
    for (std::size_t i = 0; i < pieces.size(); ++i) {
        const auto& piece = pieces[i];
        addEnd(2 * i, piece.front(), piece[1], piece.back());
        addEnd(2 * i + 1, piece.back(), piece[piece.size() - 2], piece.front());
    }

    constexpr auto kNone = std::numeric_limits<std::size_t>::max();
    std::vector<std::size_t> partner(2 * pieces.size(), kNone);
    for (auto& ends : at)
        pairEnds(std::move(ends), partner);

    std::vector<bool> used(pieces.size(), false);
    std::vector<Points> outlines;
    const auto follow = [&](std::size_t end) {
        Points outline;
        while (end != kNone && !used[end / 2]) {
            const auto& piece = pieces[end / 2];
            used[end / 2] = true;
            // The next piece starts with the last point of this one.
            if (!outline.empty())
                outline.pop_back();
            if (end % 2 == 0)
                outline.insert(outline.end(), piece.begin(), piece.end());
            else
                outline.insert(outline.end(), piece.rbegin(), piece.rend());
            end = partner[end ^ 1];
        }
        if (outline.size() >= 3)
            outlines.push_back(std::move(outline));
    };
    for (std::size_t end = 0; end < partner.size(); ++end)
        if (partner[end] == kNone)
            follow(end);
    for (std::size_t i = 0; i < pieces.size(); ++i)
        follow(2 * i);
    return outlines;
}

// The distance within which ends count as the same point. Coordinates are written with a
// limited number of digits, so ends that belong together are often a little apart.
// Nothing if there's a coordinate that is too large to work with.
std::optional<double> joinTolerance(const std::vector<Points>& a, const std::vector<Points>& b) {
    glm::dvec2 lo(std::numeric_limits<double>::max()), hi(std::numeric_limits<double>::lowest());
    double largest = 1e-9;
    for (const auto* all : {&a, &b})
        for (const auto& points : *all)
            for (const auto& p : points) {
                lo = glm::min(lo, p);
                hi = glm::max(hi, p);
                for (const double v : {p.x, p.y}) {
                    if (!(std::fabs(v) < 1e30))
                        return std::nullopt;
                    largest = std::max(largest, std::fabs(v));
                }
            }
    // The second limit is for the digits of a double, far from the origin.
    return std::max(hi.x >= lo.x ? glm::length(hi - lo) * 1e-5 : 0.0, largest * 1e-12);
}

} // namespace

struct DxfDrawing::Data {
    std::vector<Entity> entities;
    std::map<std::string, Block> blocks;
};

DxfDrawing::DxfDrawing(const std::filesystem::path& path) {
    std::ifstream f(path);
    if (!f) {
        m_error = "Cannot open file: " + chisel::util::pathToUtf8(path);
        return;
    }

    // DXF ASCII is strictly two physical lines per (group code, value) pair.
    std::vector<std::pair<int, std::string>> pairs;
    std::string codeLine, valueLine;
    while (std::getline(f, codeLine)) {
        if (!std::getline(f, valueLine))
            break; // truncated trailing group code
        std::string codeStr = trim(codeLine);
        if (codeStr.empty())
            continue;
        int code = 0;
        try {
            code = std::stoi(codeStr);
        } catch (...) {
            continue;
        }
        pairs.emplace_back(code, trim(valueLine));
    }
    if (pairs.empty()) {
        m_error = "DXF file has no content";
        return;
    }

    // Group pairs into entities: those of the ENTITIES section, and those between BLOCK
    // and ENDBLK in the BLOCKS section.
    std::string section;
    auto data = std::make_shared<Data>();
    auto& entities = data->entities;
    auto& blocks = data->blocks;
    Entity current;

    // Ends the current entity.
    Entity blockHeader;
    std::vector<Entity> blockEntities;
    const auto flushCurrent = [&] {
        Entity e = std::exchange(current, {});
        if (e.type.empty())
            return;
        if (section == "ENTITIES") {
            // An entity on "paper" is part of a page's layout, not of the model.
            if (e.getInt(67) != 1)
                entities.push_back(std::move(e));
        } else if (section == "BLOCKS") {
            if (e.type == "BLOCK") {
                blockHeader = std::move(e);
                blockEntities.clear();
            } else if (e.type == "ENDBLK") {
                blocks[blockHeader.getString(2)] = {blockHeader.getPoint(10),
                                                    std::exchange(blockEntities, {})};
            } else {
                blockEntities.push_back(std::move(e));
            }
        }
    };

    for (std::size_t i = 0; i < pairs.size(); ++i) {
        const auto& [code, value] = pairs[i];
        if (code != 0) {
            if (!current.type.empty())
                current.fields.emplace_back(code, value);
            continue;
        }
        flushCurrent();
        if (value == "EOF")
            break;
        if (value == "SECTION")
            section = i + 1 < pairs.size() && pairs[i + 1].first == 2 ? pairs[i + 1].second : "";
        else if (value == "ENDSEC")
            section.clear();
        else if (section == "ENTITIES" || section == "BLOCKS")
            current.type = value;
    }
    flushCurrent();

    m_data = std::move(data);
}

// Where the options put a drawing
static Transform placement(const DxfOptions& options) {
    return {glm::dmat2(options.scale), -options.scale * options.origin};
}

static std::string onLayer(const DxfOptions& options) {
    return options.layer.empty() ? "" : " on layer '" + options.layer + "'";
}

RawPolygon2D loadDxfPaths(const std::filesystem::path& path, const DxfOptions& options) {
    return DxfDrawing(path).outlines(options);
}

RawPolygon2D DxfDrawing::outlines(const DxfOptions& options) const {
    RawPolygon2D out;
    if (!m_data) {
        out.error = m_error;
        return out;
    }

    Collector collector(m_data->blocks, options.layer, options.resolution);
    collector.add(m_data->entities, placement(options));
    if (!collector.error.empty()) {
        out.error = collector.error;
        return out;
    }

    const auto tolerance = joinTolerance(collector.closed, collector.pieces);
    if (!tolerance) {
        out.error = "DXF file has coordinates that are too large";
        return out;
    }
    std::vector<Points> outlines = std::move(collector.closed);
    removeDuplicates(outlines, *tolerance);
    removeDuplicates(collector.pieces, *tolerance);
    for (auto& outline : joinPieces(collector.pieces, *tolerance))
        outlines.push_back(std::move(outline));

    if (!collector.unsupported.empty()) {
        std::string list;
        for (const auto& [type, count] : collector.unsupported)
            list += (list.empty() ? "" : ", ") + type + " (" + std::to_string(count) + ")";
        out.warnings.push_back("these parts of the DXF file" + onLayer(options) +
                               " aren't supported and are left out: " + list);
    }
    if (outlines.empty()) {
        out.error = "DXF file contains no outlines that enclose an area" + onLayer(options);
        return out;
    }

    for (const auto& outline : outlines) {
        std::vector<int> indices;
        indices.reserve(outline.size());
        for (const auto& p : outline) {
            indices.push_back(static_cast<int>(out.points.size()));
            out.points.emplace_back(p);
        }
        out.paths.push_back(std::move(indices));
    }
    return out;
}

DxfDrawing::Result<double> DxfDrawing::dimension(const std::string& name,
                                                 const DxfOptions& options) const {
    if (!m_data)
        return {{}, m_error};
    const auto found =
        std::find_if(m_data->entities.begin(), m_data->entities.end(), [&](const Entity& e) {
            return e.type == "DIMENSION" && (name.empty() || e.getString(1) == name) &&
                   (options.layer.empty() || e.getString(8) == options.layer);
        });
    if (found == m_data->entities.end())
        return {{},
                (name.empty() ? "there's no dimension" : "there's no dimension '" + name + "'") +
                    onLayer(options)};

    const Entity& e = *found;
    const double factor = std::fabs(options.scale);
    const glm::dvec2 p10 = e.getPoint(10), p13 = e.getPoint(13), p14 = e.getPoint(14),
                     p15 = e.getPoint(15);
    const auto degrees = [](glm::dvec2 v) {
        return std::atan2(v.y, v.x) * 180.0 / kPi;
    };
    // From 0 to less than 360
    const auto turn = [&](glm::dvec2 from, glm::dvec2 to) {
        const double angle = std::fmod(degrees(to) - degrees(from), 360.0);
        return angle < 0.0 ? angle + 360.0 : angle;
    };
    double value = 0.0;
    const int flags = e.getInt(70);
    switch (flags & 15) {
    case 0: { // horizontal, vertical, or at an angle
        const double angle = e.getDouble(50) * kPi / 180.0;
        const glm::dvec2 direction(std::cos(angle), std::sin(angle));
        value = std::fabs(glm::dot(p14 - p13, direction)) * factor;
        break;
    }
    case 1: // aligned
        value = glm::length(p14 - p13) * factor;
        break;
    case 2: // the angle between two lines, 13 to 14 and 15 to 10
        value = turn(p14 - p13, p10 - p15);
        value = std::min(value, 360.0 - value);
        break;
    case 3: // diameter
    case 4: // radius
        value = glm::length(p15 - p10) * factor;
        break;
    case 5: // the angle at 15 from 13 to 14, on the side where the arc is
        value = turn(p13 - p15, p14 - p15);
        if (turn(p13 - p15, p10 - p15) > value)
            value = 360.0 - value;
        break;
    case 6: { // the position of a point: x or y
        const glm::dvec2 position = placement(options)(p13);
        value = (flags & 64) != 0 ? position.x : position.y;
        break;
    }
    default:
        return {{}, "dimension '" + e.getString(1) + "' is of an unknown type"};
    }
    if (!std::isfinite(value))
        return {{}, "dimension '" + e.getString(1) + "' is too large"};
    return {value, {}};
}

DxfDrawing::Result<glm::dvec2> DxfDrawing::cross(const DxfOptions& options) const {
    if (!m_data)
        return {{}, m_error};
    Collector collector(m_data->blocks, options.layer, options.resolution);
    collector.add(m_data->entities, placement(options));
    if (!collector.error.empty())
        return {{}, collector.error};

    // The pieces with two points are the lines, and polylines that are as good as one.
    std::vector<std::array<glm::dvec2, 2>> lines;
    for (const auto& piece : collector.pieces)
        if (piece.size() == 2)
            lines.push_back({piece[0], piece[1]});
    // Each one is compared with all others.
    constexpr std::size_t kMaxLines = 20'000;
    if (lines.size() > kMaxLines)
        return {{}, "there are too many lines" + onLayer(options)};

    // The positions of the crossing on both lines: from 0 at the start to 1 at the end
    const auto positions = [](const auto& a, const auto& b) -> std::optional<glm::dvec2> {
        const glm::dvec2 u = a[1] - a[0], v = b[1] - b[0], w = b[0] - a[0];
        const auto det = [](glm::dvec2 p, glm::dvec2 q) {
            return p.x * q.y - p.y * q.x;
        };
        const double d = det(u, v);
        // Also if the numbers are too large
        if (!(std::fabs(d) > 1e-9 * glm::length(u) * glm::length(v)))
            return std::nullopt;
        return glm::dvec2(det(w, v), det(w, u)) / d;
    };
    constexpr double kEps = 1e-6;
    const auto isOn = [](double t) {
        return t >= -kEps && t <= 1.0 + kEps;
    };
    const auto isInside = [](double t) {
        return t > kEps && t < 1.0 - kEps;
    };
    for (std::size_t i = 0; i < lines.size(); ++i) {
        for (std::size_t j = i + 1; j < lines.size(); ++j) {
            const auto t = positions(lines[i], lines[j]);
            if (!t)
                continue;
            const bool crosses = isOn(t->x) && isOn(t->y);
            // Two lines that only share an end are a corner.
            const bool isCorner = crosses && !isInside(t->x) && !isInside(t->y);
            if ((crosses && !isCorner) || (lines.size() == 2 && !isCorner))
                return {lines[i][0] + t->x * (lines[i][1] - lines[i][0]), {}};
        }
    }
    return {{}, "there are no lines that cross" + onLayer(options)};
}

} // namespace chisel::io
