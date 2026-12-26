#pragma once
#include <algorithm>
#include <cstddef>
#include <utility>
#include <vector>

namespace chisel::csg {

// How far apart two coordinates may be that are meant to be the same, if the largest one is
// this large
inline double toleranceFor(double largest) {
    return std::max(std::min(largest, 1.0) * 1e-9, largest * 1e-12);
}

// The coordinates along one axis that have to change, and to what
class Alignment {
  public:
    struct Coordinate {
        double value;
        std::size_t shape; // which one it belongs to
    };

    // The coordinates of all shapes. Those that are within the tolerance of the lowest of them
    // become the most frequent one, unless they all belong to the same shape: there's no need
    // to change that. `largest` is the largest coordinate along any axis.
    Alignment(std::vector<Coordinate> values, double largest) {
        if (values.empty())
            return;
        std::sort(values.begin(), values.end(),
                  [](const auto& p, const auto& q) { return p.value < q.value; });
        // Turning a shape moves the rounding errors of one axis to the others. But a thin shape
        // must not collapse, however long it is.
        const double low = values.front().value, high = values.back().value;
        const double tolerance = std::min(
            std::max(toleranceFor(std::max(-low, high)), largest * 1e-15), (high - low) * 1e-6);
        std::vector<std::pair<double, std::size_t>> counts;
        std::size_t shape = 0; // the one that all of them belong to so far
        bool severalShapes = false;
        const auto alignCounted = [&] {
            const auto best =
                std::max_element(counts.begin(), counts.end(),
                                 [](const auto& p, const auto& q) { return p.second < q.second; });
            if (counts.size() > 1 && severalShapes)
                for (const auto& [value, count] : counts)
                    if (value != best->first)
                        m_changes.emplace_back(value, best->first);
            counts.clear();
            severalShapes = false;
        };
        for (const auto& [value, owner] : values) {
            if (!counts.empty() && value - counts[0].first > tolerance)
                alignCounted();
            if (counts.empty())
                shape = owner;
            severalShapes = severalShapes || owner != shape;
            if (counts.empty() || counts.back().first != value)
                counts.emplace_back(value, 0);
            ++counts.back().second;
        }
        alignCounted();
    }
    bool isNeeded() const { return !m_changes.empty(); }
    double operator()(double value) const {
        const auto it =
            std::lower_bound(m_changes.begin(), m_changes.end(), value,
                             [](const auto& change, double v) { return change.first < v; });
        return it != m_changes.end() && it->first == value ? it->second : value;
    }

  private:
    std::vector<std::pair<double, double>> m_changes; // sorted
};

} // namespace chisel::csg
