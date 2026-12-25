#pragma once
#include <string>
#include <vector>

namespace chisel::util {

// The arguments of the program in UTF-8, without its name. On Windows, main() gets them in
// the ANSI code page, which lacks most characters, so there the system is asked instead.
std::vector<std::string> programArgs(int argc, char** argv);

} // namespace chisel::util
