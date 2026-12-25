#include "FileDialog.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
// after windows.h
#include <commdlg.h>
#else
#include "util/PathUtf8.h"

#include <portable-file-dialogs.h>
#endif

#include <utility>

namespace chisel::app {

FileDialog::FileDialog() : m_impl(std::make_unique<Impl>()) {}

#ifdef _WIN32

struct FileDialog::Impl {
    std::optional<Choice> choice;
};

FileDialog::~FileDialog() = default;

std::string FileDialog::open(const std::filesystem::path& folder) {
    wchar_t file[MAX_PATH] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrInitialDir = folder.empty() ? nullptr : folder.c_str();
    ofn.lpstrFilter = L"Supported Files\0*.scad;*.stl\0OpenSCAD Files\0*.scad\0STL "
                      L"Files\0*.stl\0All Files\0*.*\0";
    ofn.nFilterIndex = 1;
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    const bool chosen = GetOpenFileNameW(&ofn) != FALSE;
    m_impl->choice = Choice{chosen ? file : L"", false};
    return {};
}

std::string FileDialog::save(const std::filesystem::path& suggested) {
    wchar_t file[MAX_PATH] = {};
    suggested.filename().native().copy(file, MAX_PATH - 1);
    const std::filesystem::path folder = suggested.parent_path();
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrInitialDir = folder.empty() ? nullptr : folder.c_str();
    ofn.lpstrFilter = L"STL Files\0*.stl\0All Files\0*.*\0";
    ofn.lpstrDefExt = L"stl";
    ofn.nFilterIndex = 1;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
    const bool chosen = GetSaveFileNameW(&ofn) != FALSE;
    m_impl->choice = Choice{chosen ? file : L"", true};
    return {};
}

bool FileDialog::isOpen() const {
    return m_impl->choice.has_value();
}

std::optional<FileDialog::Choice> FileDialog::poll() {
    return std::exchange(m_impl->choice, std::nullopt);
}

#else

namespace {

// The library's own open_file and save_file read before the start of the result if the
// dialog was cancelled, and without a program to show it they claim that something was
// chosen. So this uses the class below them.
class Dialog : public pfd::internal::file_dialog {
  public:
    Dialog(bool isSave, const std::string& title, const std::string& path,
           const std::vector<std::string>& filters)
        : file_dialog(isSave ? type::save : type::open, title, path, filters) {}

    std::string choice() {
        std::string text = m_async->result();
        if (!text.empty() && text.back() == '\n')
            text.pop_back();
        return text;
    }

    static bool isAvailable() {
        struct Probe : dialog {
            bool found() const { return is_osascript() || is_zenity() || is_kdialog(); }
        };
        pfd::settings::rescan(); // it may have been installed in the meantime
        return Probe().found();
    }
};

} // namespace

struct FileDialog::Impl {
    std::unique_ptr<Dialog> dialog;
    bool isSave = false;

    std::string show(bool save, const std::string& title, const std::filesystem::path& path,
                     const std::vector<std::string>& filters) {
        if (dialog)
            return {};
        if (!Dialog::isAvailable())
            return "File dialogs need the program zenity or kdialog. Please install one of them.";
        isSave = save;
        dialog = std::make_unique<Dialog>(save, title, util::pathToUtf8(path), filters);
        return {};
    }
};

FileDialog::~FileDialog() {
    if (m_impl->dialog && !m_impl->dialog->ready(0))
        m_impl->dialog->kill();
}

std::string FileDialog::open(const std::filesystem::path& folder) {
    // With a slash at the end, it's the folder to start in.
    return m_impl->show(false, "Open", folder.empty() ? folder : folder / "",
                        {"Supported files", "*.scad *.stl *.SCAD *.STL", "All files", "*"});
}

std::string FileDialog::save(const std::filesystem::path& suggested) {
    return m_impl->show(true, "Export STL", suggested,
                        {"STL files", "*.stl *.STL", "All files", "*"});
}

bool FileDialog::isOpen() const {
    return m_impl->dialog != nullptr;
}

std::optional<FileDialog::Choice> FileDialog::poll() {
    if (!m_impl->dialog || !m_impl->dialog->ready(0))
        return std::nullopt;
    Choice choice{util::utf8ToPath(m_impl->dialog->choice()), m_impl->isSave};
    m_impl->dialog.reset();
    return choice;
}

#endif

} // namespace chisel::app
