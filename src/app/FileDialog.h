#pragma once
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

namespace chisel::app {

// ---------------------------------------------------------------------------
// FileDialog: the system's dialogs for choosing a file. On Windows they block until they're
// closed; elsewhere they're a program of their own (zenity or kdialog on Linux), and the
// window goes on working.
// ---------------------------------------------------------------------------
class FileDialog {
  public:
    FileDialog();
    ~FileDialog(); // closes an open dialog

    // Opens a dialog to choose a model or script to open, or where to export an STL file.
    // Returns an error message, empty if it worked.
    std::string open(const std::filesystem::path& folder);
    std::string save(const std::filesystem::path& suggested);

    bool isOpen() const;

    // Once a dialog was closed: what was chosen. An empty path if it was cancelled.
    struct Choice {
        std::filesystem::path path;
        bool isSave = false;
    };
    std::optional<Choice> poll();

  private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

} // namespace chisel::app
