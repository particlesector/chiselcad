#include "StlExporter.h"

#include "util/PathUtf8.h"

#include <cmath>
#include <cstring>
#include <fstream>

namespace chisel::io {

std::string exportBinaryStl(const std::filesystem::path& outPath,
                             const std::vector<render::Vertex>& verts,
                             const std::vector<uint32_t>& indices)
{
    if (indices.size() % 3 != 0)
        return "Index count is not a multiple of 3";

    // A triangle with two equal corners isn't needed: its other two edges are the same
    // one, so without it, its neighbours still meet there.
    std::vector<uint32_t> kept;
    kept.reserve(indices.size());
    for (std::size_t i = 0; i < indices.size(); i += 3) {
        const auto& a = verts[indices[i]].pos;
        const auto& b = verts[indices[i + 1]].pos;
        const auto& c = verts[indices[i + 2]].pos;
        if (a != b && b != c && c != a)
            kept.insert(kept.end(), {indices[i], indices[i + 1], indices[i + 2]});
    }

    std::ofstream f(outPath, std::ios::binary);
    if (!f)
        return "Cannot open file for writing: " + chisel::util::pathToUtf8(outPath);

    // 80-byte header
    char header[80] = "ChiselCAD binary STL";
    f.write(header, sizeof(header));

    // Triangle count
    auto triCount = static_cast<uint32_t>(kept.size() / 3);
    f.write(reinterpret_cast<const char*>(&triCount), 4);

    // Per-triangle: normal (12) + 3 vertices (36) + attribute (2) = 50 bytes
    const uint16_t attr = 0;
    for (uint32_t i = 0; i < triCount; ++i) {
        const auto& v0 = verts[kept[i * 3 + 0]];
        const auto& v1 = verts[kept[i * 3 + 1]];
        const auto& v2 = verts[kept[i * 3 + 2]];

        // Use the first vertex normal as the face normal (flat-shaded export). For a
        // triangle without an area, 0 tells the reader to find one itself.
        glm::vec3 normal = v0.normal;
        const bool hasArea = glm::length(glm::cross(glm::dvec3(v1.pos) - glm::dvec3(v0.pos),
                                                    glm::dvec3(v2.pos) - glm::dvec3(v0.pos))) > 0.0;
        if (!hasArea || !std::isfinite(glm::dot(normal, normal)))
            normal = glm::vec3(0.0f);
        f.write(reinterpret_cast<const char*>(&normal), 12);
        f.write(reinterpret_cast<const char*>(&v0.pos),    12);
        f.write(reinterpret_cast<const char*>(&v1.pos),    12);
        f.write(reinterpret_cast<const char*>(&v2.pos),    12);
        f.write(reinterpret_cast<const char*>(&attr),       2);
    }

    if (!f)
        return "Write error";
    return {};
}

} // namespace chisel::io
