#include "FileWatcher.h"

#include <set>
#include <system_error>
#include <utility>

namespace chisel::editor {
namespace fs = std::filesystem;

// Not relative, so that it has a parent_path() and stays the same file if the program
// changes its folder.
static fs::path absolutePath(const fs::path& path) {
    std::error_code ec;
    const fs::path absolute = fs::absolute(path, ec);
    return (ec ? path : absolute).lexically_normal();
}

FileWatcher::FileWatcher(const fs::path& script, Callback onChange)
    : m_script(absolutePath(script)), m_onChange(std::move(onChange)) {
    setFiles({}, Time::max());
}

FileWatcher::Version FileWatcher::versionOf(const fs::path& file) {
    std::error_code ec;
    Version version;
    version.time = fs::last_write_time(file, ec);
    if (ec)
        return {};
    version.size = fs::file_size(file, ec);
    if (ec)
        version.size = 0;
    return version;
}

void FileWatcher::setFiles(const std::vector<fs::path>& files, Time readAt) {
    std::set<fs::path> paths{m_script};
    for (const auto& file : files)
        paths.insert(absolutePath(file));

    // The new folders are watched before looking at the files, and the old ones for as
    // long, so that no change is missed.
    auto folders = std::make_unique<FolderWatcher>();
    std::map<fs::path, bool> added;
    const auto add = [&](const fs::path& folder) {
        const auto [it, isNew] = added.try_emplace(folder, false);
        if (isNew)
            it->second = folders->add(folder);
        return it->second;
    };
    m_watching = true;
    std::map<fs::path, Version> versions;
    for (const auto& path : paths) {
        std::error_code ec;
        bool watched = add(path.parent_path());
        if (const fs::path target = fs::canonical(path, ec); !ec) // behind a symbolic link
            watched = add(target.parent_path()) && watched;
        if (const auto old = m_files.find(path); old != m_files.end()) {
            versions.insert(*old);
        } else {
            const Version version = versionOf(path);
            versions.emplace(path, version.time > readAt ? Version{} : version);
        }
        // A folder that isn't there can't be watched, which is no reason for a warning:
        // libraries are looked for in several.
        if (!watched && (path == m_script || versionOf(path) != Version{}))
            m_watching = false;
    }
    m_files = std::move(versions);
    m_folders = std::move(folders);
    m_check = true;
}

void FileWatcher::poll() {
    if (!m_folders->hasEvents() && !m_check)
        return;
    m_check = false;
    bool changed = false;
    for (auto& [path, known] : m_files) {
        // A deleted file is ignored: many programs save by replacing the old one.
        const Version version = versionOf(path);
        if (version != Version{} && version != known) {
            known = version;
            changed = true;
        }
    }
    if (changed)
        m_onChange();
}

} // namespace chisel::editor
