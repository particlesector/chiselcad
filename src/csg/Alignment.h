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
    // The coordinates of all shapes. Those that are within the tolerance of the lowest of them
    // become the most frequent one. `largest` is the largest coordinate along any axis.
    Alignment(std::vector<double> values, double largest) {
        if (values.empty())
            return;
        std::sort(values.begin(), values.end());
        // Turning a shape moves the rounding errors of one axis to the others. But a thin shape
        // must not collapse, however long it is.
        const double low = values.front(), high = values.back();
        const double tolerance = std::min(
            std::max(toleranceFor(std::max(-low, high)), largest * 1e-15), (high - low) * 1e-6);
        std::vector<std::pair<double, std::size_t>> counts;
        const auto alignCounted = [&] {
            const auto best =
                std::max_element(counts.begin(), counts.end(),
                                 [](const auto& p, const auto& q) { return p.second < q.second; });
            if (counts.size() > 1)
                for (const auto& [value, count] : counts)
                    if (value != best->first)
                        m_changes.emplace_back(value, best->first);
            counts.clear();
        };
        for (const double value : values) {
            if (!counts.empty() && value - counts[0].first > tolerance)
                alignCounted();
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
