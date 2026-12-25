#pragma once
#include "import/RawPolygon2D.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>

// What the tests of the 2D formats compare: the bounding box and the area.
struct OutlineSize {
    double minX = 1e30, minY = 1e30, maxX = -1e30, maxY = -1e30;
    double area = 0.0; // holes are only subtracted if they turn the other way

    explicit OutlineSize(const chisel::io::RawPolygon2D& polygon) {
        for (const auto& path : polygon.paths) {
            for (std::size_t i = 0; i < path.size(); ++i) {
                const auto& a = polygon.points[static_cast<std::size_t>(path[i])];
                const auto& b =
                    polygon.points[static_cast<std::size_t>(path[(i + 1) % path.size()])];
                minX = std::min<double>(minX, a.x);
                minY = std::min<double>(minY, a.y);
                maxX = std::max<double>(maxX, a.x);
                maxY = std::max<double>(maxY, a.y);
                area += (double{a.x} * b.y - double{b.x} * a.y) / 2.0;
            }
        }
        area = std::abs(area);
    }

    bool isBox(double x0, double y0, double x1, double y1) const {
        const auto near = [](double a, double b) {
            return std::abs(a - b) < 1e-3;
        };
        return near(minX, x0) && near(minY, y0) && near(maxX, x1) && near(maxY, y1);
    }
};

// A file with the given content, deleted at the end of the test. Tests can run at the
// same time in several processes.
struct TempFile {
    std::filesystem::path path;
    TempFile(const std::string& content, const std::string& extension)
        : path(std::filesystem::temp_directory_path() /
               ("chiselcad_test_" + std::to_string(std::random_device{}()) + extension)) {
        std::ofstream(path, std::ios::binary) << content;
    }
    ~TempFile() {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }
    TempFile(const TempFile&) = delete;
    TempFile& operator=(const TempFile&) = delete;
};
