#pragma once
#include <filesystem>
#include <vector>

namespace chisel::util {

// The folders in which include<> and use<> look for a file that isn't next to the
// script, in this order: those in OPENSCADPATH, OpenSCAD's and ChiselCAD's folders
// for the user's libraries, and the libraries of an OpenSCAD installation (such as
// MCAD). They need not exist.
std::vector<std::filesystem::path> libraryDirs();

// Splits a list of folders like the one in OPENSCADPATH: separated by ';' on
// Windows, and by ':' elsewhere. Empty entries are left out.
std::vector<std::filesystem::path> splitSearchPath(const std::filesystem::path::string_type& list);

} // namespace chisel::util
