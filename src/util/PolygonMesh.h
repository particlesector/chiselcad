#pragma once
#include <cstdint>
#include <glm/glm.hpp>
#include <vector>

namespace chisel::util {

// Splits a face, given as the indices of its corners, into triangles with the
// same winding, and appends them to `out`. The face may be concave, and need not
// be exactly flat. Every corner must be a valid index into `positions`.
void triangulateFace(const std::vector<glm::vec3>& positions, const std::vector<uint32_t>& face,
                     std::vector<uint32_t>& out);

// Turns all triangles of a closed mesh round if they face inwards, which would
// make Manifold treat it as a solid with a negative volume. Returns whether it did.
// A mesh that isn't closed has no inside and is normally left alone. That's only a
// heuristic, though: one whose openings cancel out, such as a box without its top
// and bottom, passes for closed. Manifold rejects such a mesh either way round.
bool orientOutwards(const std::vector<glm::vec3>& positions, std::vector<uint32_t>& triangles);

} // namespace chisel::util
