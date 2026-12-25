#pragma once
#include <filesystem>
#include <string>

namespace chisel::editor {

// Opens the file in VS Code, or else in a text editor: Notepad on Windows, the default one
// on macOS. On Linux it's the program for .scad files, or the folder for any other file.
void openInExternalEditor(const std::filesystem::path& path);

// Opens the file and jumps to a specific line/column (1-based).
void openInExternalEditor(const std::filesystem::path& path, int line, int col);

} // namespace chisel::editor
