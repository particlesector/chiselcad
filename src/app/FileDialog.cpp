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

#include <string>
#include <utility>

namespace chisel::app {

FileDialog::FileDialog() : m_impl(std::make_unique<Impl>()) {}

#ifdef _WIN32

struct FileDialog::Impl {
    std::optional<Choice> choice;
};

FileDialog::~FileDialog() = default;

// Shows one of the dialogs. `show` is GetOpenFileNameW or GetSaveFileNameW, and `path`
// starts with the name that is suggested. Returns an error message.
static std::string showDialog(decltype(&GetOpenFileNameW) show, OPENFILENAMEW& ofn,
                              const std::filesystem::path& folder, std::wstring& path) {
    // The longest path that Windows supports, not MAX_PATH
    path.resize(32768);
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFile = path.data();
    ofn.nMaxFile = static_cast<DWORD>(path.size());
    ofn.lpstrInitialDir = folder.empty() ? nullptr : folder.c_str();
    ofn.nFilterIndex = 1;
    ofn.Flags |= OFN_NOCHANGEDIR;
    if (show(&ofn) != FALSE) {
        path.resize(path.find(L'\0'));
        return {};
    }
    path.clear();
    const DWORD error = CommDlgExtendedError(); // 0 if it was cancelled
    if (error == 0)
        return {};
    return "The file dialog failed (error " + std::to_string(error) + ")";
}

std::string FileDialog::open(const std::filesystem::path& folder) {
    OPENFILENAMEW ofn{};
    ofn.lpstrFilter = L"Supported Files\0*.scad;*.stl\0OpenSCAD Files\0*.scad\0STL "
                      L"Files\0*.stl\0All Files\0*.*\0";
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST;
    std::wstring path;
    std::string error = showDialog(GetOpenFileNameW, ofn, folder, path);
    m_impl->choice = Choice{path, false};
    return error;
}

std::string FileDialog::save(const std::filesystem::path& suggested) {
    OPENFILENAMEW ofn{};
    ofn.lpstrFilter = L"STL Files\0*.stl\0All Files\0*.*\0";
    ofn.lpstrDefExt = L"stl";
    ofn.Flags = OFN_OVERWRITEPROMPT;
    std::wstring path = suggested.filename().native();
    std::string error = showDialog(GetSaveFileNameW, ofn, suggested.parent_path(), path);
    m_impl->choice = Choice{path, true};
    return error;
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
